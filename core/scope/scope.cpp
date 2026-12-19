#include "scope.hpp"

#include "core/types.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string_view>

namespace zdx {
namespace {

constexpr int frequency_limit = 4000;
constexpr int waterfall_fps = 15;
static_assert(sample_rate % waterfall_fps == 0);
constexpr int hop = sample_rate / waterfall_fps;

constexpr std::uint32_t dark = 0xff07080e;
constexpr std::uint32_t cyan = 0xff48ceff;
constexpr std::uint32_t pink = 0xffff4c9e;

constexpr std::uint32_t mix(std::uint32_t a, std::uint32_t b, int n, int d) {
    auto channel = [&](int shift) {
        const int from = (a >> shift) & 255;
        const int to = (b >> shift) & 255;
        return static_cast<std::uint32_t>((from * (d - n) + to * n) / d) << shift;
    };
    return 0xff000000 | channel(16) | channel(8) | channel(0);
}

constexpr auto waterfall_palette = [] {
    struct Stop { int level; std::uint32_t color; };
    constexpr Stop stops[] = {
        {0, dark}, {48, 0xff11132d}, {96, 0xff1d3068}, {148, 0xff184dad},
        {195, 0xff268cde}, {224, cyan}, {246, pink}, {255, 0xffffeafa},
    };
    std::array<std::uint32_t, 256> palette{};
    for (std::size_t i = 1; i < std::size(stops); ++i) {
        const auto [from, a] = stops[i - 1];
        const auto [to, b] = stops[i];
        for (int level = from; level <= to; ++level)
            palette[level] = mix(a, b, level - from, to - from);
    }
    return palette;
}();

constexpr std::string_view labels[] = {
    "0", "500", "1000", "1500", "2000", "2500", "3000", "3500", "4000 Hz",
};
constexpr std::string_view glyphs = "0123456789Hz ";
constexpr unsigned char glyph_rows[][5] = {
    {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7},
    {7, 1, 3, 1, 7}, {5, 5, 7, 1, 1}, {7, 4, 7, 1, 7},
    {7, 4, 7, 5, 7}, {7, 1, 2, 2, 2}, {7, 5, 7, 5, 7},
    {7, 5, 7, 1, 7}, {5, 5, 7, 5, 5}, {0, 7, 2, 4, 7},
    {0, 0, 0, 0, 0},
};

std::uint8_t display_level(float power) {
    // Fixed dBFS scale keeps rows comparable even when the noise floor changes.
    if (power <= 6.309573e-10f) return 0; // -92 dBFS
    if (power >= 0.2511886f) return 255;  //  -6 dBFS
    return static_cast<std::uint8_t>(std::clamp(
        (10.0f * std::log10(power) + 92.0f) * (255.0f / 86.0f) + 0.5f, 0.0f, 255.0f));
}

} // namespace

Scope::Scope() {
    const float step = 2.0f * std::numbers::pi_v<float> / fft_size;
    // Periodic Hann, scaled for unity gain on a bin-centered full scale sine.
    constexpr float gain = 4.0f / (fft_size * 32768.0f);
    bit_reverse_[0] = 0;
    for (std::size_t i = 0; i < fft_size; ++i) {
        const float phase = step * static_cast<float>(i);
        hann_[i] = gain * (0.5f - 0.5f * std::cos(phase));
        if (i != 0)
            bit_reverse_[i] = (bit_reverse_[i / 2] >> 1) | ((i & 1) * (fft_size / 2));
        if (i < twiddles_.size())
            twiddles_[i] = {std::cos(phase), -std::sin(phase)};
    }
}

void Scope::push(std::span<const std::int16_t> mono12k) {
    while (!mono12k.empty()) {
        const auto n = std::min({mono12k.size(), samples_until_fft_, fft_size - pcm_head_});
        std::copy_n(mono12k.begin(), n, pcm_.begin() + pcm_head_);
        pcm_head_ = (pcm_head_ + n) % fft_size;
        mono12k = mono12k.subspan(n);
        samples_until_fft_ -= n;
        if (samples_until_fft_ == 0) {
            analyze();
            samples_until_fft_ = hop;
        }
    }
}

void Scope::reset() {
    pcm_head_ = 0;
    samples_until_fft_ = fft_size;
    trace_.fill(0);
    history_head_ = 0;
    history_count_ = 0;
}

bool Scope::signal() const {
    unsigned sum = 0, peak = 0;
    for (unsigned value : trace_) {
        sum += value;
        peak = std::max(peak, value);
    }
    return peak > sum / width + 48; // ~16 dB above the mean trace
}

void Scope::analyze() {
    for (std::size_t i = 0; i < fft_size; ++i)
        fft_[bit_reverse_[i]] = {hann_[i] * pcm_[(pcm_head_ + i) % fft_size], 0.0f};

    for (std::size_t length = 2; length <= fft_size; length *= 2) {
        const auto half = length / 2;
        const auto stride = fft_size / length;
        for (std::size_t base = 0; base < fft_size; base += length) {
            for (std::size_t j = 0; j < half; ++j) {
                const auto a = fft_[base + j];
                const auto b = fft_[base + j + half];
                const auto w = twiddles_[j * stride];
                const Complex t{b.re * w.re - b.im * w.im, b.re * w.im + b.im * w.re};
                fft_[base + j] = {a.re + t.re, a.im + t.im};
                fft_[base + j + half] = {a.re - t.re, a.im - t.im};
            }
        }
    }

    // Max-pool the FFT bins per pixel so a narrow peak isn't averaged away.
    std::array<float, width> powers{};
    constexpr float bins_to_pixels = static_cast<float>(sample_rate * (width - 1)) /
                                     (fft_size * frequency_limit);
    for (std::size_t k = 0; k <= fft_size / 2; ++k) {
        const auto x = static_cast<std::size_t>(static_cast<float>(k) * bins_to_pixels + 0.5f);
        if (x >= powers.size()) break;
        const auto [re, im] = fft_[k];
        const float power = (re * re + im * im) * (k == 0 ? 0.25f : 1.0f);
        powers[x] = std::max(powers[x], power);
    }

    auto& row = history_[history_head_];
    for (std::size_t x = 0; x < row.size(); ++x) {
        row[x] = display_level(powers[x]);
        // Fast attack preserves new peaks. Release the trace ~3 dB per frame;
        // the waterfall keeps the unsmoothed values for timing information.
        trace_[x] = static_cast<std::uint8_t>(std::max<int>(row[x], trace_[x] - 9));
    }
    history_head_ = (history_head_ + 1) % history_rows;
    if (history_count_ < history_rows) ++history_count_;
}

void Scope::render(std::span<std::uint32_t, width * height> pixels,
                   int low_hz, int high_hz, int cursor_hz) const {
    const auto x_at = [](int hz) { return (hz * (width - 1) + frequency_limit / 2) / frequency_limit; };
    const auto marker_x = [&](int hz) { return hz >= 0 && hz <= frequency_limit ? x_at(hz) : -1; };
    const bool band = low_hz <= high_hz && low_hz <= frequency_limit && high_hz >= 0;
    const int band_start = band ? x_at(std::max(low_hz, 0)) : 0;
    const int band_end = band ? x_at(std::min(high_hz, frequency_limit)) + 1 : 0;
    const int cursor = marker_x(cursor_hz);
    const auto line = [&](int y) { return pixels.subspan(y * width, width); };

    for (int y = 0; y < spectrum_height; ++y) {
        auto row = line(y);
        const bool grid = y % 13 == 12;
        std::fill(row.begin(), row.end(), grid ? 0xff1c2436 : dark);
        std::fill(row.begin() + band_start, row.begin() + band_end,
                  grid ? 0xff20354c : 0xff0c1726);
        for (int hz = 0; hz <= frequency_limit; hz += 500)
            row[x_at(hz)] = grid ? 0xff2b3d54 : 0xff182335;
    }

    constexpr int baseline = spectrum_height - 1;
    constexpr auto fill = [] {
        std::array<std::uint32_t, spectrum_height> colors{};
        for (int y = 0; y < spectrum_height; ++y)
            colors[y] = mix(0xff121b38, 0xff163e79, baseline - y, baseline);
        return colors;
    }();
    const auto y_at = [](int level) { return baseline - (level * baseline + 127) / 255; };
    for (int x = 0; x < width; ++x) {
        const int current = trace_[x];
        const int left = x > 0 ? trace_[x - 1] : current;
        const int right = x + 1 < width ? trace_[x + 1] : current;
        if (current == 0 && left == 0 && right == 0) continue;
        const int y = y_at(current);
        for (int fy = y + 1; fy < spectrum_height; ++fy)
            pixels[fy * width + x] = fill[fy];
        const int a = (y + y_at(left)) / 2;
        const int b = (y + y_at(right)) / 2;
        const auto color = mix(0xff267bd8, 0xff9aeaff, current, 255);
        for (int ty = std::min({y, a, b}); ty <= std::max({y, a, b}); ++ty)
            pixels[ty * width + x] = color;
    }

    const auto axis = pixels.subspan(spectrum_height * width, (waterfall_top - spectrum_height) * width);
    std::fill(axis.begin(), axis.end(), 0xff101827);
    std::fill_n(line(spectrum_height).begin(), width, 0xff29405d);
    std::fill_n(line(waterfall_top - 1).begin(), width, 0xff29405d);
    for (int hz = 250; hz < frequency_limit; hz += 500)
        line(spectrum_height + 1)[x_at(hz)] = 0xff4c607c;
    for (std::size_t i = 0; i < std::size(labels); ++i) {
        const int x = x_at(static_cast<int>(i) * 500);
        line(spectrum_height + 1)[x] = 0xff698fb0;
        line(spectrum_height + 2)[x] = 0xff698fb0;
        const auto text = labels[i];
        const int text_width = static_cast<int>(text.size()) * 4 - 1;
        int tx = std::clamp(x - text_width / 2, 2, width - text_width - 2);
        for (const char c : text) {
            const auto& glyph = glyph_rows[glyphs.find(c)];
            for (int gy = 0; gy < 5; ++gy)
                for (int gx = 0; gx < 3; ++gx)
                    if (glyph[gy] & (4 >> gx))
                        line(spectrum_height + 5 + gy)[tx + gx] = 0xffb6c8de;
            tx += 4;
        }
    }

    std::size_t history_row = history_head_;
    int y = waterfall_top;
    for (std::size_t n = 0; n < history_count_; ++n, ++y) {
        history_row = history_row == 0 ? history_rows - 1 : history_row - 1;
        const auto& row = history_[history_row];
        std::transform(row.begin(), row.end(), line(y).begin(),
                       [](std::uint8_t level) { return waterfall_palette[level]; });
    }
    const auto unused = pixels.subspan(y * width);
    std::fill(unused.begin(), unused.end(), dark);

    const auto ruler = line(waterfall_top - 2);
    std::fill(ruler.begin() + band_start, ruler.begin() + band_end, 0xff235274);
    const auto draw_marker = [&](int x, std::uint32_t color, std::uint32_t waterfall_color) {
        if (x < 0) return;
        for (int py = 0; py < spectrum_height; py += 6) {
            line(py)[x] = color;
            line(py + 1)[x] = color;
        }
        ruler[x] = color;
        line(waterfall_top - 1)[x] = color;
        for (int wy = waterfall_top + 2; wy < height; wy += 6) {
            line(wy)[x] = waterfall_color;
            line(wy + 1)[x] = waterfall_color;
        }
    };
    if (band) {
        draw_marker(marker_x(low_hz), 0xff3091ba, 0xff215575);
        draw_marker(marker_x(high_hz), 0xff3091ba, 0xff215575);
    }
    if (cursor >= 0) {
        draw_marker(cursor, pink, 0xffc6508a);
        for (int py = 0; py < 3; ++py) {
            const int radius = 2 - py;
            auto row = line(py);
            std::fill(row.begin() + std::max(cursor - radius, 0),
                      row.begin() + std::min(cursor + radius + 1, width), pink);
        }
    }
}

} // namespace zdx
