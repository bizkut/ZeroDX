#include "core/wide/wide.hpp"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <fstream>
#include <iostream>

using namespace zdx::hf;

namespace {
constexpr unsigned sps = 30;
constexpr unsigned headerBytes = 23;
constexpr std::string_view knownText = "1600/2 ALN capcode 1234567 cycle 0 frame 0: ZERODX FLEX SYNTHETIC";
using Wire = std::array<uint8_t, 375>;
using Phase = std::array<uint32_t, 88>;

void expect(bool ok, std::string_view what) {
    if (!ok) {
        std::cerr << "FLEX: " << what << '\n';
        std::exit(1);
    }
}

Wire knownFrame() {
    // Public-domain tinyflex e0496db, one synthetic short-address ALN.
    // ERS omitted; the last nine blocks are the alternating idle pattern.
    constexpr uint8_t prefix[] = {
        0xaa, 0xaa, 0xaa, 0xaa, 0x78, 0xf3, 0x59, 0x39, 0x55, 0x55, 0x87, 0x0c,
        0xa6, 0xc6, 0xf0, 0x00, 0x02, 0x83, 0xae, 0xd8, 0x45, 0x12, 0x7b, 0xf8,
        0xec, 0xc1, 0x23, 0x2e, 0x08, 0x2f, 0x65, 0x2c, 0x45, 0x4c, 0x98, 0x52,
        0x0d, 0x68, 0x02, 0x4e, 0x61, 0x01, 0x00, 0x4f, 0x50, 0xac, 0x2b, 0x86,
        0x15, 0x25, 0xba, 0xe3, 0x04, 0x2d, 0x62, 0x3a, 0x5a, 0x6a, 0x4a, 0x0a,
        0x8a, 0x7a, 0x9a, 0x9a, 0x6a, 0x0a, 0xea, 0x0a, 0xea, 0xba, 0x1a, 0x0a,
        0xea, 0x8a, 0x0a, 0xea, 0xba, 0x5a, 0x0a, 0xba, 0x8a, 0xaa, 0x8a, 0x5a,
        0xda, 0xea, 0x6a,
    };
    Wire wire;
    wire.fill(0xaa);
    std::ranges::copy(prefix, wire.begin());
    return wire;
}

// Independent fixture construction with a transmitter-side serial BCH shift
// register and explicit bit-plane octets (RCR STD-43A §§3.3, 3.5).
uint32_t encode(uint32_t information) {
    unsigned reg = 0;
    uint32_t code = 0;
    for (unsigned i = 0; i < 21; ++i) {
        const auto bit = (information >> i) & 1;
        code = (code << 1) | bit;
        const bool feedback = bit != (reg >> 9);
        reg = ((reg << 1) & 1023) ^ (feedback ? 0x369 : 0);
    }
    code = (code << 11) | (reg << 1);
    return code | (std::popcount(code) % 2);
}

uint32_t checked(uint32_t fields) {
    unsigned total = 0;
    for (unsigned rest = fields >> 4; rest; rest >>= 4) total += rest % 16;
    return fields | ((15 - total) & 15);
}

void fragmentChecksum(Phase& p, unsigned header, unsigned body, unsigned count) {
    p[header] &= ~1023U;
    const auto octets = [](unsigned x) { return (x % 256) + (x / 256 % 256) + (x / 65536); };
    unsigned total = octets(p[header]);
    for (unsigned i = 0; i < count; ++i) total += octets(p[body + i]);
    p[header] |= (1023 - total) & 1023;
}

unsigned alpha(Phase& p, unsigned header, unsigned body, std::string_view text) {
    unsigned count = (unsigned(text.size()) + 3) / 3;
    std::fill_n(p.begin() + body, count, 0);
    unsigned total = 0;
    for (unsigned i = 1; i < count * 3; ++i) {
        const unsigned c = i <= text.size() ? unsigned(text[i - 1]) : 3U;
        p[body + i / 3] |= c << (7 * (i % 3));
        total += c;
    }
    p[body] |= (127 - total) & 127;
    p[header] = 0x1800;
    fragmentChecksum(p, header, body, count);
    return count + 1;
}

uint32_t vector(unsigned pointer, unsigned count, unsigned type = 5) {
    return checked((type << 4) | (pointer << 7) | (count << 14));
}

Phase phase() {
    Phase p;
    for (unsigned i = 0; i < p.size(); ++i) p[i] = i % 2 ? 0 : 0x1fffff;
    return p;
}

Wire frame(const Phase& p, uint32_t fiw = checked(4 << 4 | 37 << 8)) {
    Wire wire = knownFrame();
    const uint32_t f = encode(fiw);
    for (unsigned i = 0; i < 4; ++i) wire[14 + i] = uint8_t(f >> (24 - i * 8));
    for (unsigned block = 0; block < 11; ++block) {
        auto first = wire.begin() + headerBytes + 32 * block;
        std::fill_n(first, 32, 0);
        for (unsigned column = 0; column < 8; ++column) {
            const auto word = encode(p[block * 8 + column]);
            for (unsigned row = 0; row < 32; ++row) {
                first[row] |= ((word >> (31 - row)) & 1) << (7 - column);
            }
        }
    }
    return wire;
}

void flip(Wire& wire, unsigned word, unsigned bit) {
    wire[headerBytes + 32 * (word / 8) + bit] ^= 0x80 >> (word % 8);
}

std::vector<int16_t> waveform(const Wire& wire, unsigned lead = 0, int sign = 1, int dc = 0) {
    std::vector<int16_t> pcm;
    pcm.reserve(lead + wire.size() * 8 * sps);
    pcm.resize(lead, int16_t(dc));
    for (uint8_t byte : wire) {
        for (unsigned bit = 0x80; bit; bit >>= 1) {
            pcm.insert(pcm.end(), sps, int16_t(dc + sign * (byte & bit ? 12000 : -12000)));
        }
    }
    return pcm;
}

class Capture {
public:
    Capture() {
        Sink sink;
        sink.report = [this](Report report) { reports.push_back(std::move(report)); };
        rx = flex(Config{.kind = Kind::Flex}, std::move(sink));
    }
    void push(std::span<const int16_t> pcm, bool chunked = true) {
        constexpr unsigned chunks[] = {1, 13, 701, 2, 31, 128, 997};
        for (unsigned i = 0; !pcm.empty(); ++i) {
            const size_t n = chunked ? std::min<size_t>(chunks[i % 7], pcm.size()) : pcm.size();
            rx->push(tick, pcm.first(n));
            pcm = pcm.subspan(n);
            tick += int64_t(n);
        }
    }
    int64_t tick = 48005;
    std::vector<Report> reports;
    std::unique_ptr<Decoder> rx;
};

void verifyPage(const Report& report, std::string_view text) {
    expect(report.protocol == "FLEX" && report.text == text && !report.position, "unexpected report fields");
}

void reject(const Wire& wire, std::string_view why) {
    Capture got;
    got.push(waveform(wire, 17));
    got.rx->finish();
    expect(got.reports.empty(), why);
}

void samplesAndContinuity(const Wire& known) {
    Capture continuous, split, inverted;
    const auto pcm = waveform(known, 43);
    continuous.push(pcm, false);
    split.push(std::span(pcm).first(pcm.size() - sps));
    expect(split.reports.empty(), "reported before the phase ended");
    split.push(std::span(pcm).last(sps));
    inverted.push(waveform(known, 43, -1, 4500));
    for (const auto* c : {&continuous, &split, &inverted}) {
        expect(c->reports.size() == 1, "clean, split or inverted frame not decoded exactly once");
        verifyPage(c->reports.front(), knownText);
        expect(std::abs(c->reports.front().tick - (48005 + 43 + 32 * sps) / 4) <= 1,
               "timestamp did not use the 12 kHz clock and sync-A position");
    }
    expect(continuous.reports[0].tick == split.reports[0].tick, "chunking changed the timestamp");
    split.push(waveform(known));
    expect(split.reports.size() == 2, "back-to-back frame not decoded");

    const auto prefix = std::span(pcm).first(pcm.size() - 60 * sps);
    const auto suffix = std::span(pcm).last(60 * sps);
    Capture broken;
    broken.push(prefix);
    broken.tick += 21;
    broken.push(suffix);
    broken.rx->finish();
    expect(broken.reports.empty(), "discontinuity spliced an otherwise valid frame");
    broken.push(prefix);
    broken.rx->finish();
    broken.push(suffix);
    expect(broken.reports.empty(), "finish spliced an incomplete frame");
    broken.push(prefix);
    std::array<int16_t, 60 * sps> silence{};
    broken.push(silence);
    expect(broken.reports.empty(), "silence fabricated missing idle words");
    broken.push(prefix);
    silence.fill(12000);
    broken.push(silence);
    expect(broken.reports.empty(), "a held discriminator rail fabricated valid idle words");
    broken.push(pcm);
    expect(broken.reports.size() == 1, "did not recover after an incomplete frame");

    uint32_t random = 0x7da26411;
    auto noise = pcm;
    for (auto& sample : noise) {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        sample = int16_t(int(random % 24001) - 12000);
    }
    Capture invalid;
    invalid.push(noise);
    expect(invalid.reports.empty(), "noise produced a page");
}

void correction(const Wire& known) {
    auto wire = known;
    flip(wire, 5, 0);
    flip(wire, 5, 6);
    flip(wire, 7, 31);
    wire[14] ^= 0x20;
    wire[17] ^= 1;
    Capture fixed;
    fixed.push(waveform(wire));
    expect(fixed.reports.size() == 1, "two-bit BCH or parity-only error was not recovered");
    verifyPage(fixed.reports.front(), knownText);
    auto badFiw = wire;
    badFiw[16] ^= 0x40;
    reject(badFiw, "uncorrectable FIW emitted a page");
    flip(wire, 5, 31);
    reject(wire, "three-bit word error emitted a page");
    wire = known;
    for (unsigned bit : {2U, 10U, 29U}) flip(wire, 87, bit);
    reject(wire, "uncorrectable idle word emitted a page");
    wire = known;
    wire[22] ^= 1;
    reject(wire, "invalid Sync 2 emitted a page");
    wire = known;
    wire[4] ^= 0xe8;
    wire[10] ^= 0xe8;
    reject(wire, "unrecognized Sync 1 mode emitted a page");
}

void fields() {
    auto p = phase();
    p[0] = checked((1U << 8) | (3U << 10));
    p[1] = checked(2U << 4); // optional BIW pushes the address field forward
    p[2] = 0x8001;
    p[3] = vector(4, alpha(p, 4, 5, "HELLO"));
    Capture got;
    got.push(waveform(frame(p), 9));
    expect(got.reports.size() == 1, "address offset or exact final character boundary was lost");
    verifyPage(got.reports.front(), "1600/2 ALN capcode 1 cycle 4 frame 37: HELLO");

    reject(frame(p, checked(15U << 4)), "reserved cycle emitted a page");
    reject(frame(p, 0), "valid BCH but invalid FIW checksum emitted a page");
    auto bad = p;
    bad[0] ^= 1;
    reject(frame(bad), "valid BCH but invalid BIW checksum emitted a page");
    bad = p;
    bad[1] ^= 1;
    reject(frame(bad), "invalid optional BIW checksum emitted a page");
    bad = p;
    bad[3] ^= 1;
    reject(frame(bad), "valid BCH but invalid vector checksum emitted a page");
    bad[3] = vector(4, 3, 3);
    reject(frame(bad), "unsupported vector type emitted a page");
    for (const auto v : {vector(3, 3), vector(87, 3), vector(4, 1), vector(4, 127)}) {
        bad[3] = v;
        reject(frame(bad), "invalid message bounds emitted a page");
    }
    bad = p;
    bad[4] ^= 1;
    reject(frame(bad), "invalid alpha fragment checksum emitted a page");
    bad = p;
    bad[5] ^= 1;
    fragmentChecksum(bad, 4, 5, 2);
    reject(frame(bad), "invalid alpha signature emitted a page");
    bad = p;
    bad[4] |= 1 << 10;
    fragmentChecksum(bad, 4, 5, 2);
    reject(frame(bad), "continued page emitted an initial fragment");
    bad = p;
    bad[4] &= ~(1 << 11);
    fragmentChecksum(bad, 4, 5, 2);
    reject(frame(bad), "orphan continuation emitted a page");
    bad = p;
    bad[3] = vector(4, alpha(bad, 4, 5, "HE\3LO"));
    reject(frame(bad), "text after an ETX emitted a page");
    bad = p;
    bad[0] = checked(63U << 10);
    reject(frame(bad), "overflowing vector field emitted a page");
    bad = p;
    bad.back() = 0x1fffff;
    reject(frame(bad), "valid BCH but invalid idle pattern emitted a page");
}

void multiplePages() {
    auto p = phase();
    p[0] = checked(4U << 10);
    p[1] = 0x8001;
    p[2] = 1; // Appendix A long CAPCODE 2101249
    p[3] = 0x1ffffe;
    p[4] = vector(7, alpha(p, 7, 8, "SHORT"));
    p[5] = vector(10, alpha(p, 6, 10, "LONG"));
    Capture got;
    got.push(waveform(frame(p)));
    expect(got.reports.size() == 2, "multiple short/long page boundaries did not decode");
    verifyPage(got.reports[0], "1600/2 ALN capcode 1 cycle 4 frame 37: SHORT");
    verifyPage(got.reports[1], "1600/2 ALN capcode 2101249 cycle 4 frame 37: LONG");
    p[5] = vector(9, 3);
    reject(frame(p), "overlap in later page did not suppress earlier page");

    p = phase();
    p[0] = checked(3U << 10);
    p[1] = 0x8001;
    p[2] = 0x8002;
    p[3] = p[4] = vector(5, alpha(p, 5, 6, "SHARED"));
    Capture shared;
    shared.push(waveform(frame(p)));
    expect(shared.reports.size() == 2, "identical shared message span did not reach both addresses");
    verifyPage(shared.reports[1], "1600/2 ALN capcode 2 cycle 4 frame 37: SHARED");
}
} // namespace

int main(int argc, char** argv) {
    expect(argc <= 2, "usage: wide_flex [output.dis]");
    const auto known = knownFrame();
    samplesAndContinuity(known);
    correction(known);
    fields();
    multiplePages();
    if (argc == 2) {
        std::ofstream file(argv[1], std::ios::binary);
        for (uint16_t sample : waveform(known)) {
            const char bytes[] = {char(sample & 255), char(sample >> 8)};
            file.write(bytes, sizeof bytes);
        }
        file.close();
        expect(bool(file), "could not write discriminator fixture");
    }
}
