#pragma once
#include "core/signal_id.hpp"
#include <cstdint>
#include <span>

namespace zdx::hf {
// V ID for the data modes (RTTY, PSK31/63/125, NAVTEX, SITOR-B, DSC, SSTV,
// WeatherFax) on 12 kHz USB audio: measures the signal at the cursor (FSK
// shift and rate, PSK carrier, image sync, fax line rhythm) and names a mode
// only when that mode's decoder accepts the audio. tone_hz and reverse are
// the decoder settings that worked. dial is the USB dial in Hz, used to tell
// NAVTEX from SITOR-B by frequency.
SignalId identify_data(std::span<const int16_t> pcm, int64_t tick, int cursor_hz, int dial);
}
