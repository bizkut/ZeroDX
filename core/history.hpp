#pragma once

#include "types.hpp"
#include <algorithm>
#include <stdexcept>

namespace zdx {

// Absolute positions within one uninterrupted stream, independent of ring wrap.
// Synchronization belongs to the owner, never the DSP or storage code.
template<class T>
class History {
public:
    explicit History(size_t capacity) : samples_(capacity) {
        if (!capacity) throw std::invalid_argument("empty history");
    }
    void reset() { end_ = 0; }
    uint64_t end() const { return end_; }
    uint64_t begin() const { return end_ > samples_.size() ? end_ - samples_.size() : 0; }
    size_t size() const { return end_ - begin(); }

    void push(std::span<const T> block) {
        end_ += block.size();
        if (block.size() > samples_.size()) block = block.last(samples_.size());
        const size_t index = (end_ - block.size()) % samples_.size();
        const auto first = std::min(block.size(), samples_.size() - index);
        std::copy_n(block.begin(), first, samples_.begin() + index);
        std::copy(block.begin() + first, block.end(), samples_.begin());
    }

    size_t read(uint64_t pos, std::span<T> dest) const {
        if (pos < begin() || pos > end_) throw std::out_of_range("recording position outside history");
        const size_t index = pos % samples_.size();
        const auto n = std::min<size_t>(dest.size(), end_ - pos);
        const auto first = std::min(n, samples_.size() - index);
        std::copy_n(samples_.begin() + index, first, dest.begin());
        std::copy_n(samples_.begin(), n - first, dest.begin() + first);
        return n;
    }

    std::vector<T> snapshot() const {
        std::vector<T> result(size());
        read(begin(), result);
        return result;
    }

private:
    std::vector<T> samples_;
    uint64_t end_ = 0;
};

// Separate read cursor: pause, seek, overrun and mute never affect capture.
class ListeningBuffer {
public:
    explicit ListeningBuffer(int seconds) : history(size_t(seconds) * sample_rate) {}
    void push(int64_t tick, std::span<const int16_t> pcm, bool new_segment);
    void seek(int seconds);
    void live();
    void filter(int low, int high);
    size_t play(std::span<int16_t> output);
    uint64_t behind() const { return history.end() - cursor_; }
    int64_t first_tick() const { return origin_ + static_cast<int64_t>(history.begin()); }
    History<int16_t> history;
    bool paused = false;
    bool mute = false;
    int volume = 60;
    int low_hz = 0;
    int high_hz = 4000;
    uint64_t overruns = 0;

private:
    uint64_t cursor_ = 0;
    int64_t origin_ = 0;
    struct Stage {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        float z1 = 0, z2 = 0;
        float apply(float x);
        void configure(int frequency, bool highpass);
    } hp_, lp_;
    void reset_filter();
};

} // namespace zdx
