#include "scope.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numbers>
#include <string_view>

namespace {

constexpr int width = 320;
constexpr int height = 170;
constexpr int waterfall_top = 68;
constexpr int history_rows = height - waterfall_top;
constexpr std::size_t hop = 800;
using Frame = std::array<std::uint32_t, width * height>;

void require(bool condition, std::string_view reason) {
    if (!condition) {
        std::cerr << reason << '\n';
        std::exit(1);
    }
}

void render(const zdx::Scope& scope, Frame& frame) {
    scope.render(frame, -1, -1, -1);
}

std::span<const std::uint32_t, width> history_row(const Frame& frame, int age = 0) {
    return std::span<const std::uint32_t, width>(frame.data() + (waterfall_top + age) * width, width);
}

template<std::size_t N>
std::array<std::int16_t, N> tone(int hz) {
    std::array<std::int16_t, N> samples;
    const double phase = 2 * std::numbers::pi * hz / 12000.0;
    for (std::size_t i = 0; i < N; ++i)
        samples[i] = static_cast<std::int16_t>(std::lround(1600 * std::cos(phase * i)));
    return samples;
}

int brightness(std::uint32_t pixel) {
    return ((pixel >> 16) & 255) + ((pixel >> 8) & 255) + (pixel & 255);
}

void check_mapping() {
    zdx::Scope scope;
    Frame frame, empty;
    render(scope, empty);
    for (const auto hz : {0, 13, 1003, 2183, 3987, 4000}) {
        scope.reset();
        scope.push(tone<4096>(hz));
        render(scope, frame);
        const auto row = history_row(frame);
        const auto peak = std::ranges::max_element(row, {}, brightness);
        const auto expected = std::lround(hz * (width - 1) / 4000.0);
        require(brightness(*peak) > 250, "Tone peak disappeared into the waterfall floor");
        require(std::abs(peak - row.begin() - expected) <= 1, "Tone peak mapped to the wrong frequency");
    }
    require(std::ranges::all_of(frame, [](auto pixel) { return (pixel >> 24) == 255; }),
            "Panel contains non-opaque pixels");

    scope.reset();
    scope.push(tone<4096>(5200));
    render(scope, frame);
    require(std::ranges::equal(history_row(frame), history_row(empty)),
            "Out-of-view tone wrapped into the displayed axis");

    scope.reset();
    scope.render(frame, 0, 4000, 2000);
    require(frame[0] != empty[0] && frame[319] != empty[319] && frame[160] != empty[160],
            "Filter and cursor markers do not align with the axis endpoints and center");
    scope.render(frame, std::numeric_limits<int>::min(), -1, std::numeric_limits<int>::max());
    require(frame == empty, "Offscreen markers affected the panel");
}

void check_reset_and_chunking() {
    zdx::Scope scope, packetized;
    Frame frame, expected;
    render(scope, expected);
    scope.push(tone<5017>(1750));
    scope.reset();
    render(scope, frame);
    require(frame == expected, "Reset left a stale spectrum or waterfall row");
    const auto samples = tone<7301>(1003);
    scope.push(std::span{samples}.first(1000));
    render(scope, frame);
    require(frame == expected, "Reset did not discard the partial FFT window");
    scope.push(std::span{samples}.subspan(1000));
    constexpr std::array<std::size_t, 6> chunks{1, 219, 600, 2049, 3, 997};
    for (std::size_t at = 0, n = 0; at < samples.size(); ++n) {
        const auto count = std::min(chunks[n % chunks.size()], samples.size() - at);
        packetized.push(std::span{samples}.subspan(at, count));
        at += count;
    }
    render(scope, frame);
    render(packetized, expected);
    require(frame == expected, "PCM chunk boundaries shifted the FFT timeline");
}

void check_scroll_and_wrap() {
    zdx::Scope scope;
    Frame first, frame, empty;
    const std::array<std::int16_t, hop> silence{};
    render(scope, empty);
    scope.push(tone<2048>(1750));
    render(scope, first);
    require(!std::ranges::equal(history_row(first), history_row(empty)), "No initial waterfall row");
    scope.push(std::span{silence}.first(hop - 1));
    render(scope, frame);
    require(frame == first, "Waterfall scrolled before one sample-clock hop elapsed");
    scope.push(std::span{silence}.last(1));
    render(scope, frame);
    require(!std::ranges::equal(history_row(frame), history_row(first)), "New row did not land at the top");
    require(std::ranges::equal(history_row(frame, 1), history_row(first)), "Previous row did not scroll down");

    for (int n = 1; n < history_rows - 1; ++n) scope.push(silence);
    render(scope, frame);
    require(std::ranges::equal(history_row(frame, history_rows - 1), history_row(first)),
            "Initial row did not reach the bottom before being overwritten");
    scope.push(silence);
    render(scope, frame);
    require(!std::ranges::equal(history_row(frame, history_rows - 1), history_row(first)),
            "Initial row persisted after the history wrapped");
    for (int n = 0; n < 3; ++n) scope.push(silence);
    render(scope, frame);
    require(frame == empty, "Expired rows or peaks remained visible after silence");
}

} // namespace

int main() {
    check_mapping();
    check_reset_and_chunking();
    check_scroll_and_wrap();
}
