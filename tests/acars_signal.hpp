#pragma once
// A synthesized VHF ACARS burst: 12 kHz AM audio of one framed message.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>
#include <string_view>
#include <vector>

namespace acars_signal {
using Bytes = std::vector<uint8_t>;
using Pcm = std::vector<int16_t>;

inline uint8_t parity(uint8_t c) {
    unsigned ones = 0;
    for (int i = 0; i < 7; ++i) ones += (c >> i) & 1;
    return uint8_t(c | ((1 - (ones & 1)) << 7));
}

inline uint16_t bcs(std::span<const uint8_t> octets) {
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

inline Bytes frame(std::string_view body = payload, std::string_view hdr = header,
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

inline Pcm modulate(const Bytes& bytes, Audio cfg = {}) {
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
} // namespace acars_signal
