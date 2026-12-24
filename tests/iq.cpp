#include "core/iq.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>

using namespace zdx;

namespace {
std::vector<int16_t> tones(int rate, size_t chunk, int shift = 0) {
    // An upper-sideband tone, lower-sideband image and aliasing interferer.
    std::vector<IQ> signal(rate);
    for (int n = 0; n < rate; ++n) {
        float phase = float(2 * std::numbers::pi * (n % (rate / 100)) / (rate / 100));
        signal[n] = std::polar(.25f, phase * 10) + std::polar(.5f, phase * -18);
        if (rate > 30000) signal[n] += std::polar(.2f, phase * 144);
        // Tuned above the dial, with a DC spike on the center.
        if (shift) signal[n] = signal[n] * std::polar(1.f, float(-2 * std::numbers::pi * (int64_t(shift) * n % rate) / rate)) + .3f;
    }
    std::vector<int16_t> output;
    UsbDemod demod([&](uint32_t, int64_t tick, std::span<const int16_t> block) {
        if (tick != 72000 + int64_t(output.size())) throw std::runtime_error("shifted IQ sample clock");
        output.insert(output.end(), block.begin(), block.end());
        return true;
    }, shift);
    uint32_t seq = 0;
    for (size_t i = 0; i < signal.size(); i += chunk)
        demod.push(seq++, rate, 72000 + i, std::span(signal).subspan(i, std::min(chunk, signal.size()-i)));
    demod.finish();
    if (output.size() != 12000) throw std::runtime_error("incorrect resampled duration");
    for (int n = 200; n < 11800; ++n) {
        double expected = 8192 * std::cos(2 * std::numbers::pi * n / 12);
        if (std::abs(output[n] - expected) > 20) throw std::runtime_error("USB image, alias or delay");
    }
    return output;
}
} // namespace

int main() {
    for (int rate : {12000, 19200, 240000, 1024000}) {
        if (tones(rate, 513) != tones(rate, 16384)) throw std::runtime_error("chunk-dependent IQ");
    }
    if (tones(240000, 513, 60000) != tones(240000, 16384, 60000)) throw std::runtime_error("chunk-dependent shift");
    std::array<IQ, 1024> data{};
    data.back() = IQ(1, 1);
    uint32_t previous = 0;
    int callbacks = 0;
    UsbDemod demod([&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
        if (callbacks && (previous + 1 == seq || tick != callbacks * 180000 ||
            std::any_of(pcm.begin(), pcm.end(), [](int16_t y) { return y != 0; })))
            throw std::runtime_error("gap retained filter state or clock");
        previous = seq;
        return ++callbacks < 3;
    });
    demod.push(42, 12000, 0, data);
    data.fill({});
    demod.push(44, 12000, 180000, data);
    demod.reset();
    if (demod.push(45, 12000, 360000, data) || callbacks != 3)
        throw std::runtime_error("stop not propagated");
}
