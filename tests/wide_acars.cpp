#include "core/wide/wide.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {
using zdx::hf::Report;
using Bytes = std::vector<uint8_t>;
using Pcm = std::vector<int16_t>;

void require(bool good, const char* why) {
    if (!good) throw std::runtime_error(why);
}

uint8_t parity(uint8_t c) {
    unsigned ones = 0;
    for (int i = 0; i < 7; ++i) ones += (c >> i) & 1;
    return uint8_t(c | ((1 - (ones & 1)) << 7));
}

uint16_t bcs(std::span<const uint8_t> octets) {
    // Long division with the unreflected polynomial, the protocol's first
    // wire bit entering at the top. Bit reverse the resulting remainder.
    unsigned remainder = 0;
    auto append = [&](unsigned bit) {
        remainder = (remainder << 1) | bit;
        if ((remainder & 0x10000) != 0) remainder ^= 0x11021;
    };
    for (const auto v : octets)
        for (unsigned i = 0; i < 8; ++i) append((v >> i) & 1);
    for (int i = 0; i < 16; ++i) append(0);
    unsigned wire = 0;
    for (unsigned i = 0; i < 16; ++i) wire |= ((remainder >> (15 - i)) & 1) << i;
    return uint16_t(wire);
}

constexpr std::string_view header = "2.N12345\x15H14";
constexpr std::string_view payload = "M01AZZ1234TEST POSITION 12.5 -34.5\r\nCONTACT TEST";
constexpr size_t prekey_octets = 18;
constexpr size_t mode = prekey_octets + 5;

Bytes frame(std::string_view body = payload, std::string_view hdr = header,
            uint8_t suffix = 3, bool bad_parity = false, uint8_t start = 2) {
    Bytes bytes(prekey_octets, 0xff);
    for (uint8_t c : std::array<uint8_t, 5>{'+', '*', 0x16, 0x16, 0x01})
        bytes.push_back(parity(c));
    for (char c : hdr) bytes.push_back(parity(uint8_t(c)));
    if (!body.empty()) {
        bytes.push_back(parity(start));
        for (char c : body) bytes.push_back(parity(uint8_t(c)));
    }
    bytes.push_back(parity(suffix));
    if (bad_parity) bytes.at(mode + hdr.size() + 2) ^= 0x80;
    const uint16_t crc = bcs(std::span(bytes).subspan(mode));
    bytes.push_back(uint8_t(crc));
    bytes.push_back(uint8_t(crc >> 8));
    bytes.push_back(parity(0x7f));
    return bytes;
}

struct Audio {
    double offset = .25, ppm = 0, amplitude = 12500, noise = 0;
    int bias = 0;
    size_t lead = 29, tail = 0;
};

Pcm modulate(const Bytes& bytes, Audio cfg = {}) {
    // Continuous-time synthesis per ARINC 618 §4.4.2: phase increases
    // by pi if the bit changed, else by 2*pi. Initial slope is positive.
    const double period = 5.0 / (1 + cfg.ppm * 1e-6);
    const double start = double(cfg.lead) + cfg.offset;
    const double end = start + double(bytes.size() * 8) * period;
    const size_t length = size_t(std::ceil(end - .5)) + cfg.tail;
    Pcm pcm;
    pcm.reserve(length);
    auto encoded = [&](size_t k) { return (bytes[k / 8] >> (k % 8)) & 1; };
    uint32_t rng = 0x52f40c34;
    for (size_t i = 0; i < length; ++i) {
        const double p = (double(i) + .5 - start) / period;
        double signal = 0;
        if (p >= 0 && p < double(bytes.size() * 8)) {
            const size_t k = size_t(p);
            const bool prev = k == 0 || encoded(k - 1);
            const bool now = encoded(k) != 0;
            const double cycles = prev == now ? 1.0 : .5;
            signal = (prev ? 1 : -1) * cfg.amplitude *
                     std::sin(2 * std::numbers::pi * cycles * (p - double(k)));
        }
        rng = 1664525 * rng + 1013904223;
        const double noise = (double(rng >> 16) / 32767.5 - 1) * cfg.noise;
        pcm.push_back(int16_t(std::clamp(std::lround(signal + noise + cfg.bias), -32768l, 32767l)));
    }
    return pcm;
}

std::vector<Report> decode(std::span<const int16_t> pcm, int64_t start = 90000,
                           size_t gap_at = 0, size_t block = 119) {
    std::vector<Report> reports;
    zdx::hf::Sink sink;
    sink.report = [&](Report r) { reports.push_back(std::move(r)); };
    auto decoder = zdx::hf::acars({}, std::move(sink));
    for (size_t at = 0; at < pcm.size();) {
        size_t n = std::min(1 + at % block, pcm.size() - at);
        if (at < gap_at) n = std::min(n, gap_at - at);
        decoder->push(start + int64_t(at) + (gap_at && at >= gap_at ? 100 : 0), pcm.subspan(at, n));
        at += n;
    }
    decoder->finish();
    return reports;
}

void check_demo(const Pcm& pcm, int64_t at = 90000, size_t block = 119) {
    const auto reports = decode(pcm, at, 0, block);
    require(reports.size() == 1, "expected exactly one ACARS report");
    const auto& report = reports.front();
    require(report.protocol == "ACARS" && !report.position, "ACARS is a text-only report");
    require(report.text == "Label H1 aircraft=N12345 flight=ZZ1234: TEST POSITION 12.5 -34.5 CONTACT TEST",
            "decoded ACARS fields or text differ");
    require(std::abs(report.tick - (at + 29 + int64_t(mode * 40))) <= 2, "wrong ACARS header timestamp");
}

void negative(const Bytes& bytes, const char* message) {
    require(decode(modulate(bytes, {.tail = 100})).empty(), message);
}

void tests(const Pcm& demo) {
    constexpr std::array<uint8_t, 2> k7{0xcb, 0x37};
    require(bcs(k7) == 0x6b3e, "fixture BCS disagrees with ARINC 618 §2.2.10 vector");
    check_demo(demo);
    check_demo(demo, -300, 1);
    for (int i = 0; i < 10; ++i) {
        check_demo(modulate(frame(), {.offset = .1 * i, .ppm = i % 2 ? 400.0 : -400.0,
                                       .amplitude = i % 2 ? -10000.0 : 10000.0,
                                       .noise = 2800, .bias = 2300, .tail = 18}));
    }
    const std::string long_text = "X02AFY103A" + std::string(210, 'B');
    for (double drift : {-400.0, 400.0}) {
        const auto max = decode(modulate(frame(long_text), {.offset = .7, .ppm = drift,
                .amplitude = 16000, .noise = 1800, .bias = -700, .tail = 12}));
        require(max.size() == 1 && max[0].text.ends_with(std::string(210, 'B')), "maximum-length block lost");
    }
    const auto no_text = decode(modulate(frame("", "2.N123457_\x7f" "A"), {.tail = 6}));
    require(no_text.size() == 1 && no_text[0].text == "Label _DEL aircraft=N12345", "no-text uplink lost");

    auto bad = frame();
    bad[bad.size() - 2] ^= 4;
    negative(bad, "wrong BCS accepted");
    bad = frame(); bad.back() = parity(0x7e);
    negative(bad, "wrong BCS suffix accepted");
    bad.back() = 0xff;
    negative(bad, "DEL without odd parity accepted");
    bad = frame(); bad[prekey_octets] = parity('-');
    negative(bad, "bad bit sync accepted");
    bad = frame(); bad[prekey_octets + 2] = parity(0x17);
    negative(bad, "bad character sync accepted");
    bad = frame(); bad[prekey_octets + 4] = parity(0x02);
    negative(bad, "bad SOH accepted");
    negative(frame(payload, header, 3, true), "bad character parity accepted with recomputed BCS");
    negative(frame(payload, header, 3, false, 4), "missing STX accepted");
    negative(frame(payload, header, 0x17), "non-final ETB block accepted");
    negative(frame("M01BZZ1234LATE FRAGMENT"), "final downlink fragment accepted");
    negative(frame("M01AZZ1234\x05" "NOT TEXT"), "invalid text control accepted");
    negative(frame(payload, "2.N12345\x15P14"), "AMS downlink accepted");
    negative(frame(payload, "2.N12345\x15H1!"), "invalid block ID accepted");
    negative(frame(payload, "2.N12345\x04H14"), "invalid technical acknowledgment accepted");
    negative(frame(long_text + 'B'), "overlength block accepted");
    negative(frame("TEXT MAY BE THE LAST BLOCK", "2.N123457H1A"), "ambiguous uplink text accepted");
    require(decode(modulate({}, {.noise = 14000, .lead = 12000})).empty(), "noise became a report");

    Pcm truncated = demo;
    truncated.resize(truncated.size() - 80);
    require(decode(truncated).empty(), "truncated BCS became a report at EOF");
    truncated = demo;
    truncated.resize(truncated.size() - 5);
    require(decode(truncated).empty(), "missing final DEL bit became a report at EOF");
    truncated.resize(truncated.size() + 100);
    require(decode(truncated).empty(), "silence completed a truncated byte");
    require(decode(demo, 90000, demo.size() / 2).empty(), "frame emitted across a timestamp discontinuity");
    truncated.insert(truncated.end(), demo.begin(), demo.end());
    auto reports = decode(truncated);
    require(reports.size() == 1 && reports[0].tick > 90000 + int64_t(demo.size()),
            "truncated frame prevented fresh sync, or reported prematurely");

    Pcm repeated = demo;
    repeated.insert(repeated.end(), demo.begin(), demo.end());
    reports = decode(repeated);
    require(reports.size() == 2 && reports[1].tick - reports[0].tick == int64_t(demo.size()),
            "back-to-back blocks were duplicated or lost");
}

void le(std::ostream& out, uint32_t value, unsigned n) {
    for (unsigned i = 0; i < n; ++i) out.put(char((value >> (8 * i)) & 0xff));
}

void wav(const char* path, const Pcm& pcm) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    const uint32_t bytes = uint32_t(pcm.size() * 2);
    out.write("RIFF", 4); le(out, bytes + 36, 4);
    out.write("WAVEfmt ", 8); le(out, 16, 4); le(out, 1, 2); le(out, 1, 2);
    le(out, 12000, 4); le(out, 24000, 4); le(out, 2, 2); le(out, 16, 2);
    out.write("data", 4); le(out, bytes, 4);
    for (auto sample : pcm) le(out, uint16_t(sample), 2);
    out.close();
    require(bool(out), "failed to write WAV fixture");
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc <= 2, "usage: wide_acars [OUTPUT.wav]");
        const auto demo = modulate(frame());
        tests(demo);
        if (argc == 2) wav(argv[1], demo);
        std::cout << "ACARS waveform tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
