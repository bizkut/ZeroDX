#include "core/wide/wide.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace {
using namespace zdx::hf;
using Bytes = std::vector<uint8_t>;
using Samples = std::vector<int16_t>;

void check(bool ok, const char* failure) {
    if (!ok) throw std::runtime_error(failure);
}

void store(Bytes& bytes, size_t p, uint32_t value, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        bytes[p + i] = uint8_t(value);
        value >>= 8;
    }
}

void block(Bytes& bytes, uint8_t id, const Bytes& payload) {
    // Bit-serial CCITT, processing incoming bits MSB first.
    uint16_t remainder = 0xffff;
    for (uint8_t b : payload) {
        for (unsigned mask = 0x80; mask; mask >>= 1) {
            const bool feedback = ((b & mask) != 0) != ((remainder & 0x8000) != 0);
            remainder = uint16_t(remainder * 2);
            if (feedback) remainder ^= 0x1021;
        }
    }
    bytes.push_back(id);
    bytes.push_back(uint8_t(payload.size()));
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    bytes.push_back(uint8_t(remainder));
    bytes.push_back(uint8_t(remainder >> 8));
}

unsigned gf_product(unsigned a, unsigned b) {
    unsigned v = 0;
    while (b) {
        if (b & 1) v ^= a;
        a *= 2;
        if (a & 256) a ^= 0x11d;
        b >>= 1;
    }
    return v;
}

void parity(Bytes& frame) {
    // Generate genuine on-air parity for the fixture, independently of the
    // receiver: interleave two reversed shortened RS(255,231) codewords.
    constexpr std::array<unsigned, 25> g{
        1, 0x7a, 0x76, 0xa9, 0x46, 0xb2, 0xed, 0xd8, 0x66, 0x73, 0x96, 0xe5, 0x49,
        0x82, 0x48, 0x3d, 0x2b, 0xce, 0x01, 0xed, 0xf7, 0x7f, 0xd9, 0x90, 0x75
    };
    const size_t count = (frame.size() - 56) / 2;
    for (size_t lane = 0; lane < 2; ++lane) {
        std::array<unsigned, 255> division{};
        for (size_t i = 0; i < count; ++i)
            division[i] = frame[56 + lane + 2 * (count - 1 - i)];
        for (size_t i = 0; i < count; ++i) {
            const unsigned coefficient = division[i];
            for (size_t j = 1; j < g.size(); ++j)
                division[i + j] ^= gf_product(coefficient, g[j]);
        }
        for (size_t i = 0; i < 24; ++i) frame[8 + 24 * lane + i] = uint8_t(division[count + 23 - i]);
    }
}

constexpr double Lat = -44.123456, Lon = 171.654321, Alt = 24567.89;

struct Options {
    uint16_t number = 381, week = 2300;
    uint32_t tow = 18123;
    std::string_view serial = "V1234567";
    double lat = Lat, lon = Lon, alt = Alt;
    uint8_t sv = 9;
    bool extended = false, omit_time = false, omit_position = false, duplicate_time = false, encrypted = false;
};

Bytes make_frame(Options o = {}) {
    Bytes frame(57, 0);
    frame[56] = o.extended ? 0xf0 : 0x0f;
    Bytes status(40, 0);
    store(status, 0, o.number, 2);
    std::copy(o.serial.begin(), o.serial.end(), status.begin() + 2);
    status[10] = 28;
    status[24] = 0x32;
    block(frame, 0x79, status);
    block(frame, o.encrypted ? 0x80 : 0x7a, Bytes(42, 0));
    Bytes time(30, 0xff);
    store(time, 0, o.week, 2);
    store(time, 2, o.tow, 4);
    for (uint8_t sv = 1; sv <= 9; ++sv) {
        time[4 + 2*sv] = sv;
        time[5 + 2*sv] = 0x8a;
    }
    block(frame, o.omit_time ? 0x70 : 0x7c, time);
    block(frame, o.duplicate_time ? 0x7c : 0x7d, o.duplicate_time ? time : Bytes(89, 0));
    if (o.duplicate_time) block(frame, 0x7d, Bytes(55, 0));
    const double phi = o.lat * std::numbers::pi / 180, lambda = o.lon * std::numbers::pi / 180;
    constexpr double a = 6378137, eccentricity = 0.08181919084262149;
    constexpr double e2 = eccentricity * eccentricity;
    const double normal = a / std::sqrt(1 - e2 * std::pow(std::sin(phi), 2));
    Bytes xyz(21, 0);
    const double radius = (normal + o.alt) * std::cos(phi);
    const auto store_cm = [&](size_t at, double metres) {
        store(xyz, at, uint32_t(std::llround(metres * 100)), 4);
    };
    store_cm(0, radius * std::cos(lambda));
    store_cm(4, radius * std::sin(lambda));
    store_cm(8, (normal * (1 - e2) + o.alt) * std::sin(phi));
    xyz[18] = o.sv;
    xyz[19] = 4;
    xyz[20] = 11;
    block(frame, o.omit_position ? 0x71 : 0x7b, xyz);
    if (o.extended) block(frame, 0x7e, Bytes(166, 'A'));
    block(frame, 0x76, Bytes((o.extended ? 518 : 320) - frame.size() - 4, 0));
    parity(frame);
    return frame;
}

uint32_t noise(uint32_t& seed) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

int64_t burst(Samples& out, Bytes frame, double period = 10, bool inverted = false, size_t cut_bytes = 0,
              bool damaged_sync = false) {
    constexpr std::array<uint8_t, 8> sync{0x10, 0xb6, 0xca, 0x11, 0x22, 0x96, 0x12, 0xf8};
    // Start with the published seed and generate the repeating scrambler
    // from the documented recurrence instead of the receiver's full mask.
    std::array<uint8_t, 64> mask{
        0x96, 0x83, 0x3e, 0x51, 0xb1, 0x49, 0x08, 0x98, 0x32, 0x05, 0x59, 0x0e,
        0xf9, 0x44, 0xc6, 0x26, 0x21, 0x60, 0xc2, 0xea, 0x79, 0x5d, 0x6d, 0xa1
    };
    for (size_t i = 24; i < mask.size(); ++i)
        mask[i] = mask[i - 16] ^ mask[i - 14] ^ mask[i - 12] ^ mask[i - 10];
    std::copy(sync.begin(), sync.end(), frame.begin());
    if (damaged_sync) frame[2] ^= 0x10;
    frame.resize(frame.size() - cut_bytes);
    for (size_t i = sync.size(); i < frame.size(); ++i) frame[i] ^= mask[i % mask.size()];

    constexpr int preamble = 320;
    std::vector<int> symbols;
    symbols.reserve(preamble + 8 * frame.size());
    for (int i = 0; i < preamble; ++i) symbols.push_back(i & 1 ? 1 : -1);
    for (uint8_t b : frame)
        for (unsigned bit = 0; bit < 8; ++bit) symbols.push_back((b >> bit) & 1u ? 1 : -1);

    // Gaussian-like shaping of the ideal discriminator, with deterministic
    // noise, a changing DC offset, non-integral clock phase, and polarity.
    const double phase = 0.37;
    const int64_t start = int64_t(out.size()) + std::llround(preamble * period + phase);
    constexpr std::array<int, 9> pulse{1, 8, 28, 56, 70, 56, 28, 8, 1};
    uint32_t seed = 0x835bfa29u + uint32_t(out.size());
    const int end = int(std::ceil(period * symbols.size() + phase));
    for (int n = 0; n < end; ++n) {
        int shaped = 0;
        for (size_t j = 0; j < pulse.size(); ++j) {
            const int symbol = std::clamp(int(std::floor((n - phase + int(j) - 4) / period)),
                                          0, int(symbols.size() - 1));
            shaped += pulse[j] * symbols[symbol];
        }
        const int phase_dc = n % 11000;
        const int bias = 2100 + std::min(phase_dc, 11000 - phase_dc) / 3;
        const int perturbation = int(noise(seed) % 7401) - 3700;
        out.push_back(int16_t(bias + shaped * (inverted ? -6900 : 6900) / 256 + perturbation));
    }
    return start;
}

constexpr int64_t InputTick = 49'012;

std::vector<Report> replay(const Samples& capture) {
    std::vector<Report> result;
    Sink sink;
    sink.report = [&](Report r) { result.push_back(std::move(r)); };
    auto rx = rs41(Config{.kind = Kind::Rs41}, std::move(sink));
    constexpr std::array<size_t, 6> chunks{1, 733, 37, 2048, 13, 401};
    for (size_t i = 0, at = 0; at < capture.size(); ++i) {
        const size_t count = std::min(chunks[i % chunks.size()], capture.size() - at);
        rx->push(InputTick + int64_t(at), std::span(capture).subspan(at, count));
        at += count;
    }
    rx->finish();
    return result;
}

void has(const Report& r, std::string_view text) {
    if (r.text.find(text) == std::string::npos)
        throw std::runtime_error("expected '" + std::string(text) + "' in: " + r.text);
}

void known_fix(const Report& r, int64_t start) {
    check(r.protocol == "RS41", "wrong reporting protocol");
    check(r.position && r.position->id == "V1234567", "wrong or absent validated serial");
    check(std::abs(r.position->lat - Lat) < 1e-6, "wrong geodetic latitude");
    check(std::abs(r.position->lon - Lon) < 1e-6, "wrong geodetic longitude");
    check(std::abs(r.tick - (InputTick + start) / 4) <= 2, "wrong timebase or sync start");
    has(r, "alt 24567.89 m WGS84 ellipsoid (9 SV)");
}

void save_dis(const Samples& samples, const char* path) {
    std::ofstream out(path, std::ios::binary);
    for (int16_t value : samples) {
        const uint16_t word = uint16_t(value);
        out.put(char(word & 0xff));
        out.put(char(word >> 8));
    }
    check(bool(out), "could not write S16LE replay fixture");
}

void valid_replay(const char* artifact) {
    Samples capture(1307);
    uint32_t seed = 311;
    for (auto& sample : capture) sample = int16_t(int(noise(seed) % 25001) - 12500);
    const auto first = burst(capture, make_frame(), 10.237);
    capture.resize(capture.size() + 3501);
    const auto second = burst(capture, make_frame({.number = 382, .tow = 19123, .extended = true}), 9.755, true, 0, true);
    capture.resize(capture.size() + 903);
    burst(capture, make_frame(), 10.109, true); // A, B, A: also suppress an interleaved duplicate.
    burst(capture, make_frame({.number = 382, .tow = 19123, .extended = true}), 10.011);
    const auto reports = replay(capture);
    check(reports.size() == 2, "noisy/skewed standard and extended captures must emit two unique fixes");
    known_fix(reports[0], first);
    known_fix(reports[1], second);
    has(reports[0], "frame 381 GPS week 2300 TOW 18123 ms UTC 2024-02-04T00:00:00.123Z");
    has(reports[1], "frame 382 GPS week 2300 TOW 19123 ms UTC 2024-02-04T00:00:01.123Z");
    if (artifact) save_dis(capture, artifact);
}

void invalid_replay() {
    for (const size_t corruption : {size_t(60), size_t(153), size_t(282), size_t(319)}) {
        Samples capture;
        auto damaged = make_frame();
        damaged[corruption] ^= 0x40;
        burst(capture, std::move(damaged));
        check(replay(capture).empty(), "CRC-bad status/time/position/padding must not yield a report");
    }
    Samples capture;
    burst(capture, make_frame({.omit_position = true}));
    burst(capture, make_frame({.omit_time = true}));
    burst(capture, make_frame({.duplicate_time = true}));
    burst(capture, make_frame({.encrypted = true}));
    burst(capture, make_frame({.week = 0}));
    burst(capture, make_frame({.week = 65535}));
    burst(capture, make_frame({.tow = 604800000}));
    burst(capture, make_frame({.serial = "V0000000"}));
    burst(capture, make_frame({.serial = "V1234 67"}));
    burst(capture, make_frame({.alt = 90000}));
    burst(capture, make_frame({.alt = -6'370'000}));
    burst(capture, make_frame({.sv = 0}));
    burst(capture, make_frame({.sv = 255}));
    auto damaged = make_frame();
    damaged[57 + 1] = 0xff; // Length is not covered by the block CRC.
    burst(capture, std::move(damaged));
    // All useful fields are present here, but the frame and its last CRC are not.
    burst(capture, make_frame(), 10, false, 1);
    burst(capture, make_frame({.extended = true}), 10, false, 80);
    check(replay(capture).empty(), "invalid, incomplete and encrypted frames must stay silent");
    // Cut the extended burst in the same stream; the next header is inside
    // the duration of the original burst and must still acquire normally.
    const auto start = burst(capture, make_frame(), 10.172, true);
    const auto reports = replay(capture);
    check(reports.size() == 1, "first valid frame after rejection/truncation must recover");
    known_fix(reports[0], start);
}

void leap_and_pole() {
    Samples capture;
    burst(capture, make_frame({.week = 1800, .tow = 131772000}));
    burst(capture, make_frame({.week = 1930, .tow = 0}));
    burst(capture, make_frame({.week = 1930, .tow = 16999}));
    burst(capture, make_frame({.week = 1930, .tow = 17123}));
    burst(capture, make_frame({.week = 1930, .tow = 18000}));
    burst(capture, make_frame({.week = 2500, .lat = -90.0, .alt = 95.25}));
    const auto reports = replay(capture);
    check(reports.size() == 6, "GPS week/TOW distinguish equal frame numbers");
    has(reports[0], "UTC 2014-07-07T12:35:56.000Z");
    has(reports[1], "UTC 2016-12-31T23:59:43.000Z");
    has(reports[2], "UTC 2016-12-31T23:59:59.999Z");
    has(reports[3], "UTC 2016-12-31T23:59:60.123Z");
    has(reports[4], "UTC 2017-01-01T00:00:00.000Z");
    has(reports[5], "GPS week 2500 TOW 18123 ms UTC unknown");
    check(reports[5].position && reports[5].position->lat == -90 && reports[5].position->lon == 0,
          "a valid polar ECEF fix must not generate NaN or spurious longitude");
    has(reports[5], "alt 95.25 m WGS84 ellipsoid");
}
} // namespace

int main(int argc, char** argv) try {
    valid_replay(argc > 1 ? argv[1] : nullptr);
    invalid_replay();
    leap_and_pole();
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
