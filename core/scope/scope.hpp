#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace zdx {

// Sample-clocked 0–4000 Hz monitor. Serialize calls if used across threads.
class Scope {
public:
    Scope();
    void push(std::span<const std::int16_t> mono12k);
    // Discard partial FFT input and visible history on a retune or sample gap.
    void reset();
    // Narrow spectral prominence is a hint only, never decoder evidence.
    bool signal() const;
    // Opaque ARGB8888, row-major. Out-of-view edges and cursor are not drawn.
    void render(std::span<std::uint32_t, 320 * 170> pixels,
                int low_hz, int high_hz, int cursor_hz) const;

private:
    static constexpr int width = 320;
    static constexpr int height = 170;
    static constexpr int spectrum_height = 54;
    static constexpr int waterfall_top = 68;
    static constexpr std::size_t history_rows = height - waterfall_top;
    static constexpr std::size_t fft_size = 2048;

    struct Complex { float re, im; };
    using Row = std::array<std::uint8_t, width>;

    void analyze();

    std::array<std::int16_t, fft_size> pcm_{};
    std::array<float, fft_size> hann_;
    std::array<std::uint16_t, fft_size> bit_reverse_;
    std::array<Complex, fft_size / 2> twiddles_;
    std::array<Complex, fft_size> fft_{};
    std::size_t pcm_head_ = 0;
    std::size_t samples_until_fft_ = fft_size;

    Row trace_{};
    std::array<Row, history_rows> history_{};
    std::size_t history_head_ = 0;
    std::size_t history_count_ = 0;
};

} // namespace zdx
