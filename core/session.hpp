#pragma once
#include <atomic>
#include "core/discovery.hpp"
#include <span>
#include <string_view>

namespace zdx {
// Start of the error a transport reports when the receiver's owner refuses
// apps such as ZeroDX (only web browsers allowed, or the app channels full).
// Not a fault: never reconnect to that receiver for it.
inline constexpr std::string_view owner_refused = "Receiver refuses app connections";
struct SessionHooks {
    // True continues capture. Slots, samples, and gaps belong to this session only.
    std::function<bool(int64_t tick, std::span<const int16_t> pcm, bool first)> samples;
    std::function<void(int64_t tick, const Messages& messages)> decoded;
    // Listening only: short receiver-side status, e.g. RDS station name or squelch.
    std::function<void(std::string_view text)> status;
    // Digital sessions: the receiver's IQ before demodulation (HFDL). Set, a
    // KiwiSDR is read in IQ mode.
    std::function<bool(uint32_t seq, double rate, std::span<const IQ> iq)> iq;
    // Listening only: the data tap (see DataTap); first marks a new segment.
    std::function<bool(int64_t tick, std::span<const int16_t> pcm, bool first)> data;
    // SpyServer without control: the IQ center range it allows right now.
    std::function<void(uint32_t min_center, uint32_t max_center)> window;
    // CW: the decoder's audio pitch in Hz, followed live (the waterfall
    // cursor). Null keeps the candidate's cw_tone.
    const std::atomic<int>* cw_tone = nullptr;
};
// Synchronous; caller runs on a worker. Release all resources before returning.
// Returns normally on stop, sink false or replay EOF. Throws on connection/IO error.
void run_session(const Candidate&, Mode, SessionHooks, std::stop_token);
void play_recording(const std::filesystem::path&,SessionHooks,std::stop_token);
}
