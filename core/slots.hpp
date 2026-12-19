#pragma once

#include "types.hpp"
#include <memory>
#include <optional>

struct SRC_STATE_tag;

namespace zdx {

// All timestamps count 12 kHz ticks from Unix UTC, including half-second FT4 starts.
struct Slot {
    int64_t start;
    std::vector<int16_t> samples;
};

class Slots {
public:
    using Sink = std::function<void(Slot&&)>;
    // Receives normalized samples before discarding an initial partial UTC slot.
    // The flag marks the first block of a new continuous segment.
    using Tap = std::function<void(int64_t, std::span<const int16_t>, bool)>;
    Slots(Mode mode, Sink sink, Tap tap = {});
    explicit Slots(Tap tap); // continuous normalization without a slot decoder
    ~Slots();

    // first_tick is an estimate for the first sample. Only anchor on a new
    // sequence: subsequent arrival times include variable network buffering.
    void push(uint32_t seq, double rate, int64_t first_tick,
              std::span<const int16_t> samples, bool final = false);
    void reset(); // Also required on retune and reconnect, even if sequence matches.
    int gaps() const { return gaps_; }
    size_t pending() const { return slot_.samples.size(); }

private:
    void append(std::span<const int16_t> pcm);
    const int length_;
    Sink sink_;
    Tap tap_;
    int64_t tick_ = 0;
    bool first_ = true;
    Slot slot_{};
    int skip_ = 0;
    int gaps_ = 0;
    double rate_ = 0;
    std::optional<uint32_t> next_;
    std::unique_ptr<SRC_STATE_tag, SRC_STATE_tag* (*)(SRC_STATE_tag*)> converter_;
    std::vector<float> input_;
};

} // namespace zdx
