#pragma once
#include "core/discovery.hpp"
#include "core/iq.hpp"
#include <functional>
#include <span>
#include <stop_token>
#include <vector>

namespace zdx {
// Carrier-to-noise level of one channel: the strongest bin within +/-120 Hz
// of the channel against the median of the channel's own surroundings
// (400 Hz up to min(step/2, 4 kHz) either side). Averaged over the dwell.
struct ScanLevel { int hz; float db; };

// A level at or above this marks an AM carrier candidate, not a confirmed
// station. Measured on a public Airspy HF+ from the Cardputer (Dec 2026):
// a signal-free band peaked at 4.4 dB; MW points between 10 kHz US channels,
// where neighbours' sidebands fall, reached 10 dB on 5 of 119 (max 18.7 dB).
// Gaussian noise (tests/scan.cpp) stays below 3 dB. A carrier with
// C/N0 >= 30 dB-Hz reaches it; audible AM is typically far stronger.
inline constexpr float scan_threshold_db = 10.0f;

struct ScanPlan {
    std::vector<int> channels; // ascending original RF in Hz
    int step = 10000;          // nominal channel spacing in Hz
    int settle_ms = 300, measure_ms = 1000;
    // Nonzero: channel power, the mean over +/-bandwidth/2, against the
    // window's noise floor (10th percentile of its bins) instead of an AM
    // carrier. For FM broadcast and NFM/AM channel activity.
    int bandwidth = 0;
};
// Channel power at or above this over the noise floor marks a station or an
// active channel. Off air (public SpyServers, Dec 2026, 300 ms FM / 200 ms
// NFM dwell): channels without a transmission peaked at 3.9 dB (FM band,
// Scotland RTL), 3.1 dB (marine VHF, Portugal RTL) and 0.7 dB (PMR446 and
// 2 m, Eifel Airspy One); 48 FM stations in Scotland stood at 8 dB or more.
inline constexpr float power_threshold_db = 8.0f;

// Opens one stream centered on center_hz with at least min_rate complex
// samples/s where the source can choose; returns once the sink returns false.
using ScanCapture = std::function<void(int center_hz, int min_rate, IqSink)>;
// Receives the levels of each completed window in ascending order; false stops.
using ScanSink = std::function<bool(std::span<const ScanLevel>)>;

// Groups channels into windows that fit +/-40% of the stream rate, avoids a
// channel at the stream center when avoid_dc is set and replans once the
// actual rate is known. Throws when a stream ends early.
void scan_channels(const ScanPlan&, bool avoid_dc, int min_rate, const ScanCapture&,
                   const ScanSink&, std::stop_token);
// Scans with the receiver's own transport, one connection per window.
void run_scan(const Receiver&, const ScanPlan&, const ScanSink&, std::stop_token);
}
