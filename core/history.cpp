#include "history.hpp"
#include <cmath>
#include <numbers>

namespace zdx {

float ListeningBuffer::Stage::apply(float x) {
    float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
}

void ListeningBuffer::Stage::configure(int frequency, bool highpass) {
    *this = {};
    if (!frequency) return;
    // Second-order Butterworth section, transposed direct form II.
    const double angle = 2 * std::numbers::pi * frequency / sample_rate;
    const double cosine = std::cos(angle);
    const double alpha = std::sin(angle) / std::numbers::sqrt2;
    const double scale = 1 / (1 + alpha);
    b0 = b2 = (1 + (highpass ? cosine : -cosine)) * 0.5 * scale;
    b1 = (highpass ? -2 : 2) * b0;
    a1 = -2 * cosine * scale;
    a2 = (1 - alpha) * scale;
}

void ListeningBuffer::filter(int low, int high) {
    if (low < 0 || high <= low || high > 4000) throw std::invalid_argument("expected 0 <= low < high <= 4000 Hz");
    low_hz = low;
    high_hz = high;
    hp_.configure(low, true);
    lp_.configure(high, false);
}

void ListeningBuffer::reset_filter() {
    hp_.z1 = hp_.z2 = lp_.z1 = lp_.z2 = 0;
}

void ListeningBuffer::push(int64_t tick, std::span<const int16_t> pcm, bool new_segment) {
    if (new_segment || !history.end() || tick != origin_ + static_cast<int64_t>(history.end())) {
        origin_ = tick;
        history.reset();
        cursor_ = 0;
        reset_filter();
    }
    history.push(pcm);
    if (cursor_ < history.begin()) {
        cursor_ = history.begin();
        reset_filter();
        ++overruns;
    }
}

void ListeningBuffer::seek(int seconds) {
    auto next = static_cast<int64_t>(cursor_) + int64_t(seconds) * sample_rate;
    cursor_ = std::clamp<int64_t>(next, history.begin(), history.end());
    reset_filter();
}

void ListeningBuffer::live() {
    cursor_ = history.end() - std::min<size_t>(history.size(), sample_rate / 10);
    paused = false;
    reset_filter();
}

size_t ListeningBuffer::play(std::span<int16_t> output) {
    const auto n = paused ? 0 : history.read(cursor_, output);
    cursor_ += n;
    std::fill(output.begin() + n, output.end(), 0);
    const float gain = mute ? 0 : volume * .01f;
    for (auto& x : output.first(n)) {
        float y = gain * lp_.apply(hp_.apply(x));
        x = static_cast<int16_t>(std::clamp(y, -32768.f, 32767.f));
    }
    return n;
}

} // namespace zdx
