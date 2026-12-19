#pragma once

#include "core/types.hpp"

#include <cstdint>
#include <memory>
#include <span>

namespace zdx {

// Decode one complete UTC-aligned slot of 12 kHz mono int16 audio in one JS8
// speed: Normal (Mode::JS8, 15 s), Slow (30 s), Fast (10 s) or Turbo (6 s);
// slot_samples(mode) long. utc_seconds is the slot's UTC start, used to join
// multi-frame messages from consecutive slots of the same speed; a skipped
// slot drops partial messages. Returns readable text in transmission order.
class Js8Decoder {
public:
    explicit Js8Decoder(Mode mode = Mode::JS8);
    ~Js8Decoder();
    Messages decode(std::span<const int16_t> pcm, int64_t utc_seconds);
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace zdx
