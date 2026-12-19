#pragma once
// AX.25 UI frames for APRS tests: addresses, FCS, bit stuffing and flags as
// on-air bit strings (before NRZI), plus 1200-baud AFSK as FM IQ.
#include "core/iq.hpp"
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aprs_signal {
constexpr std::string_view flag = "01111110";
constexpr int flag_count = 16;

inline void address(std::vector<uint8_t>& out, std::string_view call, uint8_t flags) {
    for (size_t i = 0; i < 6; ++i)
        out.push_back(static_cast<uint8_t>(2 * (i < call.size() ? call[i] : ' ')));
    out.push_back(flags);
}

inline std::vector<uint8_t> ui(std::string_view info, bool path = true, std::string_view dest = "APZDX") {
    std::vector<uint8_t> bytes;
    address(bytes, dest, 0xe0);
    address(bytes, "N0CALL", path ? 0x78 : 0x79);
    if (path) {
        address(bytes, "WIDE1", 0xe2);
        address(bytes, "WIDE2", 0x65);
    }
    bytes.push_back(0x03);
    bytes.push_back(0xf0);
    bytes.insert(bytes.end(), info.begin(), info.end());
    return bytes;
}

// Bit-serial, left-shifting CRC using the polynomial in normal (not
// reflected) form. Return the FCS in chronological on-air bit order.
inline uint16_t fcs(std::string_view bits) {
    unsigned reg = 0xffff;
    for (char bit : bits) {
        const bool top = (reg & 0x8000) != 0;
        reg <<= 1;
        if (top != (bit == '1')) reg ^= 0x1021;
    }
    return static_cast<uint16_t>(~reg);
}

inline std::string byte_bits(std::span<const uint8_t> bytes) {
    std::string bits;
    for (const auto byte : bytes)
        for (unsigned mask = 1; mask < 256; mask *= 2) bits += byte & mask ? '1' : '0';
    return bits;
}

inline std::string body(std::span<const uint8_t> bytes, bool corrupt = false) {
    auto bits = byte_bits(bytes);
    const auto checksum = fcs(bits) ^ (corrupt ? 0x1000 : 0);
    for (unsigned mask = 0x8000; mask != 0; mask /= 2) bits += checksum & mask ? '1' : '0';
    std::string stuffed;
    int run = 0;
    for (const auto bit : bits) {
        stuffed += bit;
        run = bit == '1' ? run + 1 : 0;
        if (run == 5) {
            stuffed += '0';
            run = 0;
        }
    }
    return stuffed;
}

inline std::string preamble() {
    std::string result;
    for (int i = 0; i < flag_count; ++i) result += flag;
    return result;
}

inline std::string frame(std::span<const uint8_t> bytes, bool corrupt = false) {
    auto bits = preamble() + body(bytes, corrupt);
    bits += flag;
    return bits;
}


// NRZI AFSK (mark 1200 Hz, space 2200 Hz, 1200 baud) frequency-modulating a
// carrier by `deviation` Hz, as complex IQ at `rate`.
inline std::vector<zdx::IQ> fm_iq(std::string_view bits, int rate, double deviation, double amplitude = 0.4) {
    std::vector<zdx::IQ> out;
    const double samples_per_bit = rate / 1200.0;
    bool mark = false;
    double tone = 0, carrier = 0;
    size_t made = 0;
    for (size_t i = 0; i < bits.size(); ++i) {
        if (bits[i] == '0') mark = !mark;
        const auto end = size_t(std::lround((i + 1) * samples_per_bit));
        for (; made < end; ++made) {
            tone += 2 * std::numbers::pi * (mark ? 1200 : 2200) / rate;
            carrier += 2 * std::numbers::pi * deviation * std::sin(tone) / rate;
            out.emplace_back(float(amplitude * std::cos(carrier)), float(amplitude * std::sin(carrier)));
        }
    }
    return out;
}
} // namespace aprs_signal
