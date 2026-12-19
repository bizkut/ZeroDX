#include "core/wide/wide.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace zdx::hf;
using Bytes = std::vector<uint8_t>;
using Bits = std::vector<bool>;

void require(bool ok, std::string_view message) {
    if (!ok) throw std::runtime_error(std::string(message));
}

void set(Bytes& data, int bit, int count, uint32_t value) {
    for (int b = 0; b < count; ++b) {
        const auto mask = static_cast<uint8_t>(0x80 >> ((bit + b) % 8));
        auto& byte = data[(bit + b) / 8];
        if ((value >> (count - 1 - b)) & 1) byte |= mask;
        else byte &= static_cast<uint8_t>(~mask);
    }
}

Bytes class_a(unsigned type, unsigned id, int lon, int lat, unsigned repeat = 0) {
    Bytes body(21);
    set(body, 0, 6, type);
    set(body, 6, 2, repeat);
    set(body, 8, 30, id);
    set(body, 38, 4, 5);
    set(body, 42, 8, 128);
    set(body, 50, 10, 152);
    set(body, 60, 1, 1);
    set(body, 61, 28, static_cast<uint32_t>(lon));
    set(body, 89, 27, static_cast<uint32_t>(lat));
    set(body, 116, 12, 903);
    set(body, 128, 9, 91);
    set(body, 137, 6, 59);
    set(body, 149, 19, 0x1fff);
    return body;
}

Bytes class_b(unsigned type, unsigned id, int lon, int lat) {
    Bytes body(type == 19 ? 39 : 21);
    set(body, 0, 6, type);
    set(body, 8, 30, id);
    set(body, 46, 10, 1022);
    set(body, 57, 28, static_cast<uint32_t>(lon));
    set(body, 85, 27, static_cast<uint32_t>(lat));
    set(body, 112, 12, 3599);
    set(body, 124, 9, 511);
    set(body, 133, 6, 60);
    if (type == 19) set(body, 263, 8, 37);
    return body;
}

Bytes long_range() {
    Bytes body(12);
    set(body, 0, 6, 27);
    set(body, 6, 2, 3);
    set(body, 8, 30, 503123456);
    set(body, 44, 18, 90906); // +151.51 degrees
    set(body, 62, 17, static_cast<uint32_t>(-20310)); // -33.85 degrees
    set(body, 79, 6, 32);
    set(body, 85, 9, 140);
    set(body, 94, 1, 1);
    return body;
}

Bits link_bits(std::span<const uint8_t> data) {
    Bits bits;
    for (unsigned byte : data)
        for (unsigned mask = 1; mask != 256; mask <<= 1)
            bits.push_back((byte & mask) != 0);
    return bits;
}

// Generate the complemented check bits with the forward (x^16 + x^12 +
// x^5 + 1) polynomial applied to serial wire bits. Unlike the receiver,
// this does not use reflected octet updates or an FCS residue.
uint16_t parity(const Bits& wire) {
    unsigned reg = 0xffff;
    for (bool bit : wire) {
        const bool feedback = ((reg & 0x8000) != 0) != bit;
        reg = (reg * 2) & 0xffff;
        if (feedback) reg ^= 0x1021;
    }
    return static_cast<uint16_t>(~reg);
}

struct FrameOptions {
    bool bad_fcs = false, no_end = false, abort = false, omit_last_stuff = false;
};

Bits packet(const Bytes& body, FrameOptions options) {
    Bits wire;
    for (int i = 0; i < 24; ++i) wire.push_back((i % 2) != 0);
    const Bits flag{0, 1, 1, 1, 1, 1, 1, 0};
    wire.insert(wire.end(), flag.begin(), flag.end());
    auto data = link_bits(body);
    const uint16_t check = parity(data) ^ (options.bad_fcs ? 0x4000u : 0u);
    for (unsigned mask = 0x8000; mask; mask >>= 1) data.push_back((check & mask) != 0);
    int ones = 0;
    for (size_t i = 0; i < data.size(); ++i) {
        const bool bit = data[i];
        wire.push_back(bit);
        ones = bit ? ones + 1 : 0;
        if (ones == 5) {
            if (!(options.omit_last_stuff && i + 1 == data.size())) wire.push_back(false);
            ones = 0;
        }
    }
    if (options.abort) wire.insert(wire.end(), {0, 1, 1, 1, 1, 1, 1, 1, 1, 0});
    if (!options.no_end) wire.insert(wire.end(), flag.begin(), flag.end());
    return wire;
}

class Recording {
public:
    void gap(int length) {
        while (length-- > 0) pcm.push_back(static_cast<int16_t>(900 + noise(1600)));
    }

    size_t burst(const Bytes& body, double period = 5.0, int amplitude = 13500,
                 int offset = 1100, FrameOptions options = {}) {
        const size_t start = pcm.size();
        const auto wire = packet(body, options);
        std::vector<int> symbols;
        int sign = 1;
        for (bool bit : wire) {
            if (!bit) sign = -sign;
            symbols.push_back(sign);
        }
        // GMSK instantaneous frequency = the NRZI rectangular pulse train
        // convolved with the BT=.4 Gaussian. Integrate that Gaussian over
        // each symbol analytically to sample the discriminator waveform.
        constexpr double sigma = 0.332;
        constexpr double normalizer = std::numbers::sqrt2 * sigma;
        for (int n = 0; n < (symbols.size() + 2) * period; ++n) {
            const double t = (n - 0.37) / period;
            const int center = static_cast<int>(std::floor(t));
            double frequency = 0;
            for (int s = std::max(0, center - 2);
                 s <= center + 2 && s < static_cast<int>(symbols.size()); ++s) {
                frequency += symbols[s] * 0.5 *
                    (std::erf((s + 1 - t) / normalizer) - std::erf((s - t) / normalizer));
            }
            pcm.push_back(static_cast<int16_t>(amplitude * frequency + offset + noise(2100)));
        }
        return start;
    }

    std::vector<int16_t> pcm;
private:
    int noise(int peak) {
        seed_ = 1664525u * seed_ + 1013904223u;
        return static_cast<int>(seed_ >> 16) % (2 * peak + 1) - peak;
    }
    uint32_t seed_ = 314159u;
};

std::vector<Report> decode(const Recording& record, int64_t origin = 0) {
    std::vector<Report> reports;
    Sink sink;
    sink.report = [&](Report report) { reports.push_back(std::move(report)); };
    auto rx = ais({.kind = Kind::Ais}, std::move(sink));
    const auto pcm = std::span(record.pcm);
    const size_t sizes[]{1, 73, 4, 511, 9, 81, 1600};
    for (size_t at = 0, i = 0; at != pcm.size(); ++i) {
        const auto n = std::min(sizes[i % std::size(sizes)], pcm.size() - at);
        rx->push(origin + static_cast<int64_t>(at), pcm.subspan(at, n));
        at += n;
    }
    rx->finish();
    return reports;
}

bool contains(const Report& report, std::string_view part) { return report.text.find(part) != std::string::npos; }

void fix(const Report& report, std::string_view id, double lat, double lon) {
    require(report.protocol == "AIS" && report.position.has_value(), "expected AIS map point");
    require(report.position->id == id && std::abs(report.position->lat - lat) < 1e-9 &&
            std::abs(report.position->lon - lon) < 1e-9, "position or MMSI was decoded incorrectly");
}

void save(const Recording& record, const char* path) {
    std::ofstream out(path, std::ios::binary);
    for (int16_t sample : record.pcm) {
        const auto bits = static_cast<uint16_t>(sample);
        out.put(static_cast<char>(bits & 0xff));
        out.put(static_cast<char>(bits >> 8));
    }
    out.close();
    require(out.good(), "could not write discriminator fixture");
}

void positive(const char* path) {
    Recording record;
    record.gap(45);
    const auto a = class_a(1, 366123456, -73500000, 28500000);
    const auto first = record.burst(a);
    record.gap(109);
    record.burst(class_a(1, 366123456, -73500000, 28500000, 1), 5.011, -8500, 4500);
    record.gap(113);
    record.burst(class_a(2, 366123456, 0, 0), 4.992, 12500, -3400);
    record.gap(67);
    record.burst(class_a(3, 366123456, -73500300, 28500000, 2));
    record.gap(111);
    record.burst(class_b(18, 235123456, 180 * 600000, -90 * 600000), 4.994, -9200, -2800);
    record.gap(143);
    record.burst(class_b(19, 983661234, 55263000, -25161000), 5.012, 12800, 3900);
    record.gap(121);
    record.burst(long_range());
    record.gap(81);
    auto unavailable = class_a(1, 366123456, 0, 91 * 600000);
    set(unavailable, 50, 10, 1023);
    set(unavailable, 116, 12, 3600);
    set(unavailable, 128, 9, 511);
    set(unavailable, 137, 6, 60);
    record.burst(unavailable);
    record.gap(3 * 48000);
    record.burst(a); // A periodic report must not be suppressed forever.
    record.gap(49);
    constexpr int64_t origin = 4 * 17321;
    const auto reports = decode(record, origin);
    require(reports.size() == 8, "expected eight AIS bursts after relay suppression");
    fix(reports[0], "366123456", 47.5, -122.5);
    require(contains(reports[0], "Type 1 Class A") && contains(reports[0], "SOG 15.2 kn") &&
            contains(reports[0], "COG 90.3 deg") && contains(reports[0], "HDG 91 deg"), "Class A fields");
    const int64_t tick = (origin + static_cast<int64_t>(first) + 157) / 4;
    require(std::abs(reports[0].tick - tick) <= 1, "timestamp isn't on replay's 12 kHz clock");
    fix(reports[1], "366123456", 0, 0);
    require(contains(reports[1], "Type 2 Class A"), "Class A type 2");
    fix(reports[2], "366123456", 47.5, -122.5005);
    require(contains(reports[2], "Type 3 Class A") && contains(reports[2], "repeat 2"),
            "relay received in isolation is still a report");
    fix(reports[3], "235123456", -90, 180);
    require(contains(reports[3], "Type 18 Class B") && contains(reports[3], "SOG 102.2+ kn") &&
            !contains(reports[3], "HDG"), "Class B fields");
    fix(reports[4], "983661234", -41.935, 92.105);
    require(contains(reports[4], "Type 19 Class B") && contains(reports[4], "ship type 37"),
            "extended Class B ship type");
    fix(reports[5], "503123456", -33.85, 151.51);
    require(contains(reports[5], "Type 27 long-range Class A/B") && contains(reports[5], "COG 140 deg") &&
            contains(reports[5], "position age >5s"), "long range scaling, units and latency");
    require(!reports[6].position && contains(reports[6], "MMSI 366123456 position unavailable") &&
            !contains(reports[6], "SOG") && !contains(reports[6], "COG") && !contains(reports[6], "HDG"),
            "unavailable fields must not reuse the vessel's previous fix or motion");
    fix(reports[7], "366123456", 47.5, -122.5);
    if (path) save(record, path);
}

void negative() {
    auto body = class_a(1, 366987654, -55260000, 25160000);
    Recording record;
    record.gap(700);
    const auto add = [&](const Bytes& b, FrameOptions options = {}) {
        const auto start = record.burst(b, 5.001, 11500, 3300, options);
        record.gap(89);
        return start;
    };
    add(body, {.bad_fcs = true});
    add(body, {.abort = true});
    add(body, {.no_end = true});
    // Find a fixture that needs a stuffed zero immediately before its closing
    // flag, then remove that zero while leaving the payload and FCS intact.
    auto tail_stuff = body;
    bool has_final_stuff = false;
    for (unsigned i = 0; i < 256 && !has_final_stuff; ++i) {
        tail_stuff.back() = static_cast<uint8_t>(i);
        has_final_stuff = packet(tail_stuff, {}).size() ==
                          1 + packet(tail_stuff, {.omit_last_stuff = true}).size();
    }
    require(has_final_stuff, "test fixture did not have a terminal stuffed zero");
    add(tail_stuff, {.omit_last_stuff = true});
    auto short_frame = body;
    set(short_frame, 0, 6, 19); // Correct FCS and one-slot length, wrong for type 19.
    add(short_frame);
    auto long_frame = body;
    long_frame.resize(90, 0xe1);
    add(long_frame);
    add(class_a(1, 0, 600000, 600000));
    add(class_a(1, 1073741823, 600000, 600000));
    add(class_a(1, 366987654, 600000, 90 * 600000 + 1));
    add(class_a(1, 366987654, -180 * 600000 - 1, 600000));
    auto invalid_heading = body;
    set(invalid_heading, 128, 9, 360);
    add(invalid_heading);
    auto invalid_course = body;
    set(invalid_course, 116, 12, 3601);
    add(invalid_course);
    add(class_a(4, 366987654, 600000, 600000));
    const auto valid_start = add(body); // Recover on a fresh flag.
    record.burst(class_b(18, 235987654, 600000, 600000), 5.0, 12000, 1100, {.no_end = true});
    const auto reports = decode(record);
    require(reports.size() == 1, "invalid length, CRC, identity, fields or missing flag were accepted");
    require(reports.front().tick >= static_cast<int64_t>(valid_start / 4),
            "bad burst was emitted before the only valid start");
    fix(reports.front(), "366987654", 25160000.0 / 600000, -92.1);
}

} // namespace

int main(int argc, char** argv) {
    constexpr std::array<uint8_t, 9> crc_test{'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    require(parity(link_bits(crc_test)) == 0x7609, "CRC-16/IBM-SDLC check word (wire bit order)");
    positive(argc > 1 ? argv[1] : nullptr);
    negative();
}
