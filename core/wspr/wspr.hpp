#pragma once

#include "core/types.hpp"

namespace zdx {

// Decode a complete, UTC-aligned 120-second slot of 12 kHz USB audio.
// utc_seconds is the first sample's Unix time; incomplete or unaligned slots
// return no messages. The passband is centered at 1500 Hz above dial_hz; DT is
// relative to the nominal WSPR transmit start, one second into the slot.
Messages decode_wspr(std::span<const int16_t> pcm, int64_t utc_seconds, int dial_hz);

} // namespace zdx
