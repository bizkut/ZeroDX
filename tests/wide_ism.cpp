#include "core/wide/wide.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

using namespace zdx::hf;

namespace {
constexpr int Rate = 250000;
constexpr int Wh2Dial = 433920000;
constexpr int Wh1080Dial = 868350000;
constexpr int64_t Start = 920003;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

uint64_t packet(unsigned id, int temperature, unsigned humidity, unsigned type = 4) {
    const unsigned signed_magnitude = temperature < 0 ? unsigned(-temperature) | 0x800 : unsigned(temperature);
    const uint64_t data = ((uint64_t(type) << 28) | (id << 20) | (signed_magnitude << 8) | humidity) << 8;
    // Long-divide the whole message by x^8 + x^5 + x^4 + 1 to generate CRC.
    uint64_t remainder = data;
    for (int bit = 39; bit >= 8; --bit)
        if (remainder & (1ull << bit)) remainder ^= 0x131ull << (bit - 8);
    return (0xffull << 40) | data | remainder;
}

using WeatherFrame = std::array<uint8_t, 10>;
WeatherFrame weather_packet(uint8_t gust = 20, uint8_t humidity = 74, uint8_t type = 0xa) {
    // ID 0x5c, -3.6 C (400 - 36 on the wire), wind 13 counts,
    // 0x123 rain bucket tips, direction ESE, low battery.
    WeatherFrame frame{uint8_t((type << 4) | 5), 0xc1, 0x6c, humidity, 13, gust, 0x01, 0x23, 0x15, 0};
    unsigned remainder = 0;
    for (const auto byte : frame) {
        remainder = (remainder << 8) | byte;
        for (int bit = 15; bit >= 8; --bit)
            if (remainder & (1u << bit)) remainder ^= 0x131u << (bit - 8);
    }
    frame.back() = uint8_t(remainder);
    return frame;
}

struct Wave {
    std::vector<uint8_t> iq;
    uint32_t rng = 0x28b12589;
    size_t samples() const { return iq.size() / 2; }

    int noise() {
        rng = rng * 1664525u + 1013904223u;
        return int((rng >> 24) % 25) - 12;
    }

    void render(int count, int level = 0) {
        // Rotating carrier (+31.25 kHz), DC error and independent channel noise.
        static constexpr std::array cosine{16, 11, 0, -11, -16, -11, 0, 11};
        for (int n = 0; n < count; ++n) {
            const size_t phase = samples() % cosine.size();
            iq.push_back(uint8_t(135 + level * cosine[phase] / 16 + noise()));
            iq.push_back(uint8_t(123 + level * cosine[(phase + 6) % cosine.size()] / 16 + noise()));
        }
    }

    void send(uint64_t word, int level, int count = 48, int bad_gap_bit = -1) {
        for (int n = 0; n < count; ++n) {
            if (n) render(n == bad_gap_bit ? 425 : 250 + (n * 7 % 37) - 18);
            const bool one = ((word >> (47 - n)) & 1) != 0;
            render((one ? 125 : 375) + (n * 11 % 31) - 15, level);
        }
    }

    void send_weather(const WeatherFrame& frame, int level, int count = 80, int preamble = 8) {
        bool previous_one = false;
        for (int n = -preamble; n < count; ++n) {
            // Independently documented receivers observe constant 1 ms gaps
            // or 0.5 ms gaps after ones. Exercise both variants.
            if (n != -preamble) render(preamble == 7 && previous_one ? 125 : 259);
            const bool one = n < 0 || ((frame[size_t(n / 8)] >> (7 - n % 8)) & 1) != 0;
            render(one ? 136 : 381, level);
            previous_one = one;
        }
    }
};

std::vector<Report> decode(const Wave& wave, bool fragmented = true, int dial = Wh2Dial) {
    std::vector<Report> reports;
    Sink sink;
    sink.report = [&](Report report) { reports.push_back(std::move(report)); };
    Config config;
    config.kind = Kind::Ism;
    config.dial = dial;
    auto decoder = ism(config, Rate, Start, std::move(sink));
    const std::span iq(wave.iq);
    if (fragmented) {
        // A mixture of one sample and odd numbers of complex samples per push.
        size_t at = 0, samples = 1;
        while (at < iq.size()) {
            const auto size = std::min(samples * 2, iq.size() - at);
            decoder->push(iq.subspan(at, size));
            at += size;
            samples = (samples * 29u + 21u) % 641u + 1u;
        }
    } else {
        decoder->push(iq);
    }
    decoder->finish();
    return reports;
}

void expect_report(const Report& report, int64_t first_sample, std::string_view text,
                   std::string_view protocol = "Fine Offset WH2") {
    require(report.protocol == protocol && report.text == text && !report.position,
            "ISM report fields differ from transmitted payload");
    const int64_t tick = Start + first_sample * 12000 / Rate;
    require(std::abs(report.tick - tick) <= 2, "ISM report not timestamped near packet start");
}

void write_fixture(const char* path, const Wave& wave) {
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(wave.iq.data()), std::streamsize(wave.iq.size()));
    output.close();
    require(bool(output), "failed writing CU8 fixture");
}
} // namespace

int main(int argc, char** argv) {
    const auto a = packet(167, -76, 57);
    const auto b = packet(34, 243, 81);
    const auto updated = packet(167, -75, 57);
    Wave fixture;
    fixture.render(4033);
    const auto first = fixture.samples();
    fixture.send(a, 28);
    fixture.render(1757);
    const auto second = fixture.samples();
    fixture.send(b, 65);
    fixture.render(1933);
    fixture.send(a, 40);
    fixture.render(3147);
    for (const bool fragmented : {true, false}) {
        const auto reports = decode(fixture, fragmented);
        require(reports.size() == 2, "expected two distinct reports from noisy CU8 and one repeat");
        expect_report(reports[0], first, "id=167 temperature=-7.6 C humidity=57%");
        expect_report(reports[1], second, "id=34 temperature=24.3 C humidity=81%");
    }

    Wave interference;
    interference.render(2500);
    const auto interfered = interference.samples();
    // Sustain a weaker second carrier inside the fourth preamble gap. The
    // gap remains visible relative to the established packet's signal level.
    for (int n = 0; n < 3; ++n) {
        if (n) interference.render(250);
        interference.render(125, 65);
    }
    interference.render(65);
    interference.render(80, 26);
    interference.render(105);
    // Reposition bits 4–48 to the start of this partial waveform.
    interference.send(a << 3, 65, 45);
    interference.render(2200);
    const auto with_spur = decode(interference);
    require(with_spur.size() == 1, "weaker in-gap interference broke a framing pulse");
    expect_report(with_spur[0], interfered, "id=167 temperature=-7.6 C humidity=57%");

    Wave repetitions;
    repetitions.render(2000);
    repetitions.send(a, 40);
    repetitions.render(1900);
    const auto changed = repetitions.samples();
    repetitions.send(updated, 40);
    repetitions.render(2 * Rate + 3000);
    const auto later = repetitions.samples();
    repetitions.send(updated, 40);
    repetitions.render(1900);
    const auto updates = decode(repetitions);
    require(updates.size() == 3, "changed or later readings were discarded as duplicates");
    expect_report(updates[1], changed, "id=167 temperature=-7.5 C humidity=57%");
    expect_report(updates[2], later, "id=167 temperature=-7.5 C humidity=57%");

    Wave invalid;
    invalid.render(2200);
    invalid.send(a ^ 1, 45); // wrong CRC
    invalid.render(2200);
    invalid.send(a ^ (1ull << 45), 45); // wrong preamble, CRC unchanged
    invalid.render(2200);
    invalid.send(packet(167, -76, 57, 5), 45); // valid CRC, wrong device type
    invalid.render(2200);
    invalid.send(packet(167, 700, 57), 45); // valid CRC, temperature out of range
    invalid.render(2200);
    invalid.send(packet(167, -76, 101), 45); // valid CRC, humidity out of range
    invalid.render(2200);
    invalid.send(a, 45, 48, 22); // valid bits and CRC, wrong inter-symbol spacing
    invalid.render(2200);
    invalid.send(a, 45);
    invalid.render(250);
    invalid.render(125, 45); // valid prefix but overlong burst, not a WH2 packet
    invalid.render(2200);
    require(decode(invalid).empty(), "bad framing, CRC or sensor fields produced a report");
    const auto recovered = invalid.samples();
    invalid.send(a, 36);
    invalid.render(2200);
    const auto recovery = decode(invalid);
    require(recovery.size() == 1, "malformed bursts prevented recovery of the next valid packet");
    expect_report(recovery[0], recovered, "id=167 temperature=-7.6 C humidity=57%");

    Wave truncated;
    truncated.render(4500);
    truncated.send(a, 40, 31);
    truncated.render(2000);
    require(decode(truncated).empty(), "truncated payload produced a report");
    Wave no_end;
    no_end.render(2500);
    no_end.send(a, 40);
    no_end.render(200);
    require(decode(no_end).empty(), "EOF substituted for a measured end-of-frame gap");

    const auto weather = weather_packet();
    Wave uhf_fixture;
    uhf_fixture.render(3700);
    const auto weather_start = uhf_fixture.samples();
    uhf_fixture.send_weather(weather, 45);
    uhf_fixture.render(4000);
    uhf_fixture.send_weather(weather, 55, 80, 7);
    uhf_fixture.render(3000);
    const auto gust_change = uhf_fixture.samples();
    uhf_fixture.send_weather(weather_packet(25), 36, 80, 7);
    uhf_fixture.render(3500);
    const auto uhf_reports = decode(uhf_fixture, true, Wh1080Dial);
    require(uhf_reports.size() == 2, "expected two WH1080 weather reports and one suppressed repeat");
    expect_report(uhf_reports[0], weather_start,
                  "id=92 temperature=-3.6 C humidity=74% wind=4.42 m/s gust=6.80 m/s direction=112.5 deg rain_total=87.3 mm battery=low",
                  "Fine Offset WH1080");
    expect_report(uhf_reports[1], gust_change,
                  "id=92 temperature=-3.6 C humidity=74% wind=4.42 m/s gust=8.50 m/s direction=112.5 deg rain_total=87.3 mm battery=low",
                  "Fine Offset WH1080");
    require(decode(uhf_fixture).empty() && decode(fixture, true, Wh1080Dial).empty(),
            "a sensor protocol was accepted on the other RF band");

    Wave bad_weather;
    auto corrupted = weather;
    corrupted[5] ^= 0x01;
    bad_weather.render(3200);
    bad_weather.send_weather(corrupted, 45);
    bad_weather.render(3200);
    bad_weather.send_weather(weather_packet(20, 74, 0xb), 45); // time subtype, valid CRC
    bad_weather.render(3200);
    bad_weather.send_weather(weather_packet(20, 101), 45); // implausible RH, valid CRC
    bad_weather.render(3200);
    bad_weather.send_weather(weather, 45, 79); // truncated CRC followed by silence
    bad_weather.render(3200);
    bad_weather.send_weather(weather, 45, 80, 6); // short preamble, valid CRC
    bad_weather.render(3200);
    bad_weather.send_weather(weather, 45); // no terminal gap at EOF
    require(decode(bad_weather, true, Wh1080Dial).empty(), "invalid or incomplete WH1080 burst produced a report");

    if (argc > 1) write_fixture(argv[1], fixture);
    if (argc > 2) write_fixture(argv[2], uhf_fixture);
}
