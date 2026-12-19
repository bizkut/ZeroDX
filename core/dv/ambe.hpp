#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>

namespace zdx {

// AMBE synthesis is stateful: one decoder for each independent voice channel.
class AmbeVoice {
public:
    AmbeVoice();
    ~AmbeVoice();
    void reset();
    void dstar(const std::array<uint8_t, 9>& bytes, std::span<int16_t, 160> pcm);
    void dmr(std::span<const uint8_t, 72> bits, std::span<int16_t, 160> pcm);
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace zdx
