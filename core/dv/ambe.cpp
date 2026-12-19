#include "ambe.hpp"
#include <mbelib-neo/mbelib.h>
#include <stdexcept>

namespace zdx {

struct AmbeVoice::State {
    mbe_parms current{}, previous{}, enhanced{};
};

AmbeVoice::AmbeVoice() : state_(std::make_unique<State>()) { reset(); }
AmbeVoice::~AmbeVoice() = default;

void AmbeVoice::reset() {
    mbe_initMbeParms(&state_->current, &state_->previous, &state_->enhanced);
}

void AmbeVoice::dstar(const std::array<uint8_t, 9>& bytes, std::span<int16_t, 160> pcm) {
    char frame[4][24]{}, scratch[49];
    if (mbe_decodeDStarDVData(bytes.data(), frame) < 0 ||
        mbe_processAmbe3600x2400Frame(pcm.data(), nullptr, frame, scratch,
            &state_->current, &state_->previous, &state_->enhanced) < 0)
        throw std::runtime_error("invalid D-STAR AMBE frame");
}

void AmbeVoice::dmr(std::span<const uint8_t, 72> bits, std::span<int16_t, 160> pcm) {
    // Four interleaved 18-bit columns, MSB first within each AMBE+2 codeword.
    char frame[4][24]{}, scratch[49];
    constexpr int lengths[] = {24, 23, 11, 14};
    int bit = 0;
    for (int row = 0; row < 4; ++row) {
        for (int col = lengths[row] - 1; col >= 0; --col, ++bit)
            frame[row][col] = bits[(bit % 18) * 4 + bit / 18];
    }
    if (mbe_processAmbe3600x2450Frame(pcm.data(), nullptr, frame, scratch,
            &state_->current, &state_->previous, &state_->enhanced) < 0)
        throw std::runtime_error("invalid DMR AMBE+2 frame");
}

} // namespace zdx
