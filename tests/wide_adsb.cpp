#include "core/wide/wide.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
using namespace zdx::hf;
using Frame = std::array<uint8_t, 14>;
constexpr int rate = 2'000'000;
constexpr int burst_samples = 240;
constexpr int64_t start_tick = 12'345;

// Published ICAO-addressed DF17 vectors: Junzi Sun, The 1090 Megahertz Riddle,
// Aircraft Identification and Airborne Position worked examples.
constexpr std::string_view klm = "8D4840D6202CC371C32CE0576098";
constexpr std::string_view even = "8D40621D58C382D690C8AC2863A7";
constexpr std::string_view odd = "8D40621D58C386435CC412692AD6";
// Edward's worked Decoding ADS-B Position example, ICAO 75804B.
constexpr std::string_view cebu_even = "8D75804B580FF2CF7E9BA6F701D0";
constexpr std::string_view cebu_odd = "8D75804B580FF6B283EB7A157117";

void require(bool ok, const char* failure) {
    if (!ok) throw std::runtime_error(failure);
}

Frame bytes(std::string_view text) {
    const auto digit = [](char c) { return c >= 'A' ? c - 'A' + 10 : c - '0'; };
    Frame result{};
    for (size_t i = 0; i < result.size(); ++i)
        result[i] = static_cast<uint8_t>(16 * digit(text[2 * i]) + digit(text[2 * i + 1]));
    return result;
}

bool bit(const Frame& frame, int n) { return (frame[n / 8] & (0x80u >> (n % 8))) != 0; }

void set(Frame& frame, int first, int width, unsigned value) {
    for (int i = 0; i < width; ++i) {
        const int n = first + i;
        const auto mask = static_cast<uint8_t>(0x80u >> (n % 8));
        if ((value >> (width - 1 - i)) & 1u) frame[n / 8] |= mask;
        else frame[n / 8] &= static_cast<uint8_t>(~mask);
    }
}

// Modifying a payload intentionally must not rely on the production CRC code.
// Divide the full, zero-padded dividend by the 25-bit generator in place.
Frame seal(Frame frame) {
    auto divided = frame;
    set(divided, 88, 24, 0);
    for (int pos = 0; pos < 88; ++pos) {
        if (!bit(divided, pos)) continue;
        for (int k = 0; k < 25; ++k)
            if (0x1fff409u & (1u << (24 - k)))
                divided[(pos + k) / 8] ^= static_cast<uint8_t>(0x80u >> ((pos + k) % 8));
    }
    std::copy(divided.begin() + 11, divided.end(), frame.begin() + 11);
    return frame;
}

enum class Defect { None, Preamble, Symbol };

class Wave {
    uint32_t random_ = 19540814;
    std::vector<uint8_t> data_;

    int noise() {
        random_ = random_ * 1664525u + 1013904223u;
        return static_cast<int>((random_ >> 24) % 17) - 8;
    }

    void sample(int level, size_t phase) {
        constexpr std::array<std::array<int, 2>, 4> carrier{{{65, -54}, {54, 65}, {-65, 54}, {-54, -65}}};
        data_.push_back(static_cast<uint8_t>(130 + level * carrier[phase][0] / 100 + noise()));
        data_.push_back(static_cast<uint8_t>(126 + level * carrier[phase][1] / 100 + noise()));
    }

public:
    void gap(size_t count) {
        while (count--) sample(0, 0);
    }

    // Independent RF fixture: positions in half-microseconds, PPM MSB first,
    // deterministic additive I/Q noise, DC bias, and 22% pulse spill to the next sample.
    size_t burst(const Frame& frame, size_t length = burst_samples, Defect defect = Defect::None) {
        const size_t start = data_.size() / 2;
        std::array<int, burst_samples> pulse{};
        for (auto n : {0, 2, 7, 9}) pulse[n] = 100;
        for (int n = 0; n < 112; ++n) pulse[16 + 2 * n + !bit(frame, n)] = 100;
        if (defect == Defect::Preamble) pulse[12] = 100;
        for (size_t n = 0; n < length; ++n) {
            const int level = (78 * pulse[n] + (n ? 22 * pulse[n - 1] : 0)) / 100;
            sample(level, ((start + n) / 5) % 4);
        }
        if (defect == Defect::Symbol) {
            // A nominally correct bit with less contrast than the noise can resolve.
            constexpr int weak_bit = 106;
            const size_t offset = 2 * (start + 16 + 2 * weak_bit);
            for (auto n = offset; n < offset + 4; ++n) data_[n] = 128;
            data_[offset + 2 * !bit(frame, weak_bit)] = 131;
        }
        return start;
    }

    size_t burst(std::string_view frame, size_t length = burst_samples, Defect defect = Defect::None) {
        return burst(bytes(frame), length, defect);
    }

    std::span<const uint8_t> data() const { return data_; }
};

class Receiver {
public:
    std::vector<Report> reports;
    std::unique_ptr<IQDecoder> decoder;

    Receiver() {
        Sink sink;
        sink.report = [this](Report report) { reports.push_back(std::move(report)); };
        decoder = adsb({Kind::Adsb}, rate, start_tick, std::move(sink));
    }

    void feed(std::span<const uint8_t> data) {
        constexpr std::array<size_t, 6> chunk_sizes{2, 14, 712, 46, 248, 562};
        for (size_t n = 0; !data.empty(); ++n) {
            const size_t bytes = std::min(chunk_sizes[n % chunk_sizes.size()], data.size());
            decoder->push(data.first(bytes));
            data = data.subspan(bytes);
        }
    }

    void silence(size_t samples) {
        static const auto quiet = [] {
            std::array<uint8_t, 32768> data;
            data.fill(128);
            return data;
        }();
        while (samples) {
            const auto n = std::min(samples, quiet.size() / 2);
            decoder->push(std::span(quiet).first(n * 2));
            samples -= n;
        }
    }
};

void check_fix(const Report& report, std::string_view id, double lat, double lon) {
    require(report.position.has_value(), "matching position not reported");
    const auto& fix = *report.position;
    require(fix.id == id, "position attributed to wrong aircraft");
    require(std::abs(fix.lat - lat) < 1e-6 && std::abs(fix.lon - lon) < 1e-6, "wrong global CPR coordinate");
}

void known_answer(const char* output) {
    Wave wave;
    wave.gap(557);
    const auto identity = wave.burst(klm);
    wave.gap(201);
    const auto first_position = wave.burst(odd);
    wave.gap(1207);
    const auto second_position = wave.burst(even);
    wave.gap(362);
    wave.burst(klm, 212); // No report from an incomplete final burst.

    Receiver rx;
    rx.feed(wave.data());
    rx.decoder->finish();
    require(rx.reports.size() == 3, "known-answer stream must produce three reports");
    const std::array offsets{identity, first_position, second_position};
    for (size_t i = 0; i < offsets.size(); ++i) {
        const auto& report = rx.reports[i];
        require(report.protocol == "ADS-B", "incorrect report protocol");
        require(report.tick == start_tick + static_cast<int64_t>(offsets[i]) * 12'000 / rate,
                "incorrect preamble timestamp across chunks");
    }
    require(rx.reports[0].text == "4840D6 KLM1023", "published callsign did not decode");
    require(!rx.reports[0].position && !rx.reports[1].position, "single CPR half made a position");
    require(rx.reports[1].text == "40621D 38000 ft baro" && rx.reports[2].text == rx.reports[1].text,
            "published barometric altitude did not decode");
    check_fix(rx.reports[2], "40621D", 52.25720214843750, 3.91937255859375);

    if (output) {
        std::ofstream stream(output, std::ios::binary);
        const auto data = wave.data();
        stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        stream.close();
        require(bool(stream), "could not write CU8 fixture");
    }
}

void interleaved_aircraft() {
    Wave wave;
    wave.burst(cebu_even);
    wave.burst(odd);
    wave.burst(cebu_odd);
    wave.burst(even);

    Receiver rx;
    rx.feed(wave.data());
    require(rx.reports.size() == 4, "interleaved aircraft lost a report");
    require(!rx.reports[0].position && !rx.reports[1].position, "paired different ICAO addresses");
    require(rx.reports[2].text == "75804B 2175 ft baro", "second published altitude did not decode");
    check_fix(rx.reports[2], "75804B", 10.2162144547802, 123.889128586342);
    check_fix(rx.reports[3], "40621D", 52.25720214843750, 3.91937255859375);
}

void invalid_waveforms() {
    Wave wave;
    wave.gap(4000);
    wave.burst(klm, burst_samples, Defect::Preamble);
    wave.burst(klm, burst_samples, Defect::Symbol);
    auto corrupt = bytes(odd);
    corrupt[13] ^= 1;
    wave.burst(corrupt);
    auto not_df17 = bytes(klm);
    set(not_df17, 0, 5, 18);
    wave.burst(seal(not_df17));
    auto reserved_char = bytes(klm);
    set(reserved_char, 40, 6, 31);
    wave.burst(seal(reserved_char));
    wave.gap(593);
    wave.burst(even);
    wave.burst(odd, burst_samples - 1);

    Receiver rx;
    rx.feed(wave.data());
    rx.decoder->finish();
    require(rx.reports.size() == 1 && rx.reports[0].text == "40621D 38000 ft baro",
            "noise, malformed modulation/identification, bad CRC, non-DF17, or truncation yielded a report");
    require(!rx.reports[0].position, "corrupted odd half entered CPR state");
}

void invalid_pairs_and_altitude() {
    Wave wave;
    wave.burst(even);
    wave.burst(even); // Two same-parity messages are not a pair.
    auto bad_lat = bytes(odd);
    set(bad_lat, 54, 17, 0); // The even/odd reconstruction places latitude outside [-90, 90].
    wave.burst(seal(bad_lat));
    auto bad_lon = bytes(odd);
    set(bad_lon, 71, 17, 52194); // Same latitude zone, but its two reconstructions are >3 NM apart.
    wave.burst(seal(bad_lon));
    auto no_position = bytes(odd);
    set(no_position, 32, 8, 0);
    set(no_position, 52, 18, 0);
    set(no_position, 70, 18, 0);
    wave.burst(seal(no_position)); // A valid altitude-only TC0 must not retain old CPR state.
    auto gnss = bytes(odd);
    set(gnss, 32, 5, 20);
    wave.burst(seal(gnss));
    auto gillham = bytes(even);
    set(gillham, 40, 12, 0x228); // Mode C pulses B1+B2+C2: Trans-Cal EET-200 table, p. 19.
    wave.burst(seal(gillham));

    Receiver rx;
    rx.feed(wave.data());
    require(rx.reports.size() == 7, "valid standalone altitude reports were dropped");
    for (size_t i = 0; i < 6; ++i)
        require(!rx.reports[i].position, "malformed or absent pair made a position");
    require(rx.reports[4].text == "40621D 38000 ft baro", "type-zero pressure altitude did not decode");
    require(rx.reports[5].text == "40621D 38000 ft GNSS", "GNSS height units/source mislabeled");
    require(rx.reports[6].text == "40621D 1000 ft baro", "Gillham altitude did not decode");
    check_fix(rx.reports[6], "40621D", 52.25720214843750, 3.91937255859375);
}

void position_without_altitude() {
    auto southern_odd = bytes(odd);
    auto southern_even = bytes(even);
    // Negating the CPR fractions modulo 2^17 mirrors the published location
    // into the southwestern hemisphere. TC11 still carries valid position.
    set(southern_odd, 40, 12, 0);
    set(southern_odd, 54, 17, 131072 - 74158);
    set(southern_odd, 71, 17, 131072 - 50194);
    set(southern_even, 40, 12, 0);
    set(southern_even, 54, 17, 131072 - 93000);
    set(southern_even, 71, 17, 131072 - 51372);

    Wave wave;
    wave.burst(seal(southern_odd));
    wave.burst(seal(southern_even));
    Receiver rx;
    rx.feed(wave.data());
    require(rx.reports.size() == 1 && rx.reports[0].text == "40621D airborne position",
            "missing altitude prevented a valid fix or yielded a bogus altitude");
    check_fix(rx.reports[0], "40621D", -52.25720214843750, -3.91937255859375);
}

void discontinuity() {
    Wave pre, post;
    pre.burst(even);
    pre.burst(klm);
    post.burst(odd);
    post.burst(klm);

    constexpr size_t prefix_bytes = 150;
    constexpr size_t split = 2 * burst_samples + prefix_bytes;
    Receiver rx;
    rx.feed(pre.data().first(split));
    rx.decoder->finish();
    rx.feed(pre.data().subspan(split));
    rx.feed(post.data());
    rx.decoder->finish();
    require(rx.reports.size() == 3, "discontinuity bridged a partial frame or lost the new segment");
    require(!rx.reports[1].position, "discontinuity paired CPR across segments");
    require(rx.reports[2].text == "4840D6 KLM1023", "did not recover a full new-segment callsign");
}

void pair_age() {
    Wave first, second;
    first.burst(odd);
    second.burst(even);
    for (const size_t delta : {size_t(10 * rate), size_t(10 * rate + 1)}) {
        Receiver rx;
        rx.feed(first.data());
        rx.silence(delta - burst_samples);
        rx.feed(second.data());
        require(rx.reports.size() == 2, "age gate lost a valid altitude frame");
        if (delta == 10 * rate) {
            check_fix(rx.reports[1], "40621D", 52.25720214843750, 3.91937255859375);
        } else {
            require(!rx.reports[1].position, "CPR pair exceeded ten seconds by one input sample");
        }
    }
}
} // namespace

int main(int argc, char** argv) try {
    known_answer(argc > 1 ? argv[1] : nullptr);
    interleaved_aircraft();
    invalid_waveforms();
    invalid_pairs_and_altitude();
    position_without_altitude();
    discontinuity();
    pair_age();
    std::cout << "1090ES ADS-B replay tests passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
