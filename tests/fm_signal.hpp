#pragma once
// Broadcast FM test signal: 1 kHz audio, stereo pilot and L-R, and RDS
// groups carrying PI 6A42 / PS "ZERODXFM", as complex IQ at `rate`.
#include "core/iq.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <random>
#include <vector>

namespace fm_signal {
using zdx::IQ;
inline constexpr double tau = 2 * std::numbers::pi;
// RDS reference from tests/wide_analog.cpp: NRSC-4-A Annex B check words,
// PI 6A42, PS "ZERODXFM", biphase pulses per §1.7.
using Group = std::array<uint32_t, 4>;
constexpr Group ze{0x1a90810, 0x01002e8, 0x388797c, 0x169146a};
constexpr Group ro{0x1a90810, 0x0300408, 0x1a90bbc, 0x1493f42};
constexpr Group dx{0x1a90810, 0x010099a, 0x388797c, 0x11160a8};
constexpr Group fm{0x1a90810, 0x0300f7a, 0x1a90bbc, 0x119344b};

// One 26-bit block: 16 data bits and their check word (generator 0x5B9)
// XOR the block's offset word (A 0x0FC, B 0x198, C 0x168, D 0x1B4).
inline uint32_t block(uint16_t data, uint32_t offset) {
    uint32_t r = uint32_t(data) << 10;
    for (int shift = 15; shift >= 0; --shift)
        if (r & (1u << (shift + 10))) r ^= 0x5b9u << shift;
    return uint32_t(data) << 10 | (r ^ offset);
}
// Group 0A segment `segment` of programme service name `ps` (8 bytes) for PI 6A42.
inline Group ps_group(std::string_view ps, int segment) {
    const auto at = size_t(2 * segment);
    return {block(0x6A42, 0x0fc), block(uint16_t(0x0400 | segment), 0x198), block(0xE21E, 0x168),
            block(uint16_t(uint8_t(ps[at]) << 8 | uint8_t(ps[at + 1])), 0x1b4)};
}

inline double impulse(double t) {
    const auto sinc = [](double x) {
        const double z = std::numbers::pi * x;
        return std::abs(z) < 1e-9 ? 1.0 : std::sin(z) / z;
    };
    return sinc(4 * t + .5) + sinc(4 * t - .5);
}

inline std::vector<IQ> broadcast(int rate, int repeats, std::vector<Group> groups = {ze, ro, dx, fm}) {
    std::vector<double> polarity;
    int encoded = 0;
    auto bit = [&](unsigned v) { encoded ^= v & 1; polarity.push_back(encoded ? -1 : 1); };
    for (int i = 12; i >= 0; --i) bit(0b1011100101101u >> i);
    for (int r = 0; r < repeats; ++r)
        for (const auto& g : groups)
            for (auto block : g)
                for (int i = 25; i >= 0; --i) bit(block >> i);
    constexpr int radius = 6, resolution = 256;
    std::vector<double> pulse(2 * radius * resolution + 1);
    for (size_t i = 0; i < pulse.size(); ++i) {
        const double time = double(i) / resolution - radius;
        pulse[i] = impulse(time + .25) - impulse(time - .25);
    }
    const double subcarrier = 57000, bit_rate = subcarrier / 48;
    const size_t count = size_t(rate * (polarity.size() / bit_rate + 0.05));
    std::vector<IQ> out(count);
    std::mt19937 rng(3);
    std::normal_distribution<double> noise(0, 0.004);
    double phase = 0.7;
    for (size_t i = 0; i < count; ++i) {
        const double t = double(i) / rate, symbols = t * bit_rate - .5;
        const int center = int(std::floor(symbols));
        double biphase = 0;
        for (int j = std::max(0, center - radius + 1); j <= std::min(int(polarity.size()) - 1, center + radius); ++j)
            biphase += polarity[j] * pulse[size_t(std::lround((symbols - j + radius) * resolution))];
        const double pilot = tau * 19000 * t + .31;
        const double dev = 30000 * std::sin(tau * 1000 * t) + 6500 * std::cos(pilot) +
                           8000 * std::cos(tau * 9000 * t) * std::cos(2 * pilot) + 2000 * biphase * std::sin(3 * pilot);
        phase += tau * dev / rate;
        out[i] = IQ(float(0.7 * std::cos(phase) + noise(rng)), float(0.7 * std::sin(phase) + noise(rng)));
    }
    return out;
}

}
