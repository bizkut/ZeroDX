#pragma once
#include "core/types.hpp"
#include <optional>

namespace zdx {
struct SignalId {
    std::optional<Mode> mode; // none for noise, ambiguity or unsupported signals
    std::string reason;
    float bandwidth = 0, spacing = 0, baud = 0, period = 0; // Hz, Hz, symbols/s, seconds; zero when unknown
    int tone_hz = 0; // measured CW pitch, or data-mode decoder tone, for a confirmed switch
    bool reverse = false; // data modes: FSK polarity the decoder accepted
};
// One uninterrupted segment of 12 kHz mono; tick is its first sample in 12 kHz units.
SignalId identify_signal(std::span<const int16_t> pcm, int64_t tick, int cursor_hz);
}
