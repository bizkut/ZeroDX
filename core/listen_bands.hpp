#pragma once
#include "core/listen.hpp"
#include <span>
#include <string>
#include <vector>

namespace zdx {

struct ListenBand {
    const char* name; // Short UI label, at most 12 characters.
    int low, high;    // Inclusive original RF range in Hz.
    int initial;      // Aligned channel inside [low, high], in Hz.
    int step;         // Nominal channel spacing in Hz.
    Demod demod;      // Initial demodulator for this band.
    int cut = 0;      // Initial filter for `demod`; 0 uses default_cut().
};
// The filter to start `demod` with on this band.
inline int band_cut(const ListenBand& band, Demod demod) {
    return band.cut && demod == band.demod ? band.cut : default_cut(demod);
}

// Bands are ordered: default 49 m SW (initial 6070000 Hz), the remaining SW
// broadcast meter bands 120..11 m, MW 9/10 kHz, amateur voice bands, then the
// two 11 m CB channel plans, VHF airband (AM only), LW broadcasting, NDB, then
// VHF/UHF FM banks (broadcast, marine, PMR446, amateur, weather) and the
// 8.33 kHz airband. Frequencies are original RF Hz.
//
// Regular bands use channels low + n*step in [low, high]. "Marine VHF" lists
// the ITU-R Appendix 18 channels (ship and coast frequencies, not the gap
// between) and "Airband 8.33" every 8.33 kHz carrier. The two CB banks
// have 40 channels each: "CB US/CEPT" uses the irregular US/CEPT plan where
// 27.235/27.245/27.255 MHz are channels 24/25/23 in ascending RF order, and
// "CB UK 40" uses 27.60125..27.99125 MHz in 10 kHz steps. CB banks start in
// AM; the UI mode switch may select AM or SSB (for example USB) while keeping
// the same bank and channel plan, using the cut/low rules from listen.hpp.
std::span<const ListenBand> listen_bands();

// Next channel in ascending RF order (direction > 0) or descending order
// (direction < 0), wrapping within the band. hz may be off-grid or outside
// [low, high]: the nearest channel in the requested direction is returned.
// Other direction values behave like +1.
int step_dial(const ListenBand& band, int hz, int direction);

// Index of the named band, or -1. Saved memories store indices, so new banks
// are appended; look them up by name rather than position.
int listen_band(std::string_view name);

// What N Scan does on a bank: AM carriers (HF AM banks), broadcast stations
// with their RDS names (WFM), channel activity (NFM, VHF/UHF AM), or nothing.
enum class ScanKind { None, Carrier, Broadcast, Activity };
ScanKind scan_kind(const ListenBand& band);
// The level scan for a bank (channels, measure time, channel-power width).
struct ScanPlan;
ScanPlan scan_plan(const ListenBand& band);

// True for banks stepped through a channel list (CB US/CEPT, Marine VHF,
// Airband 8.33) rather than a regular raster.
bool listed_band(const ListenBand& band);

// Every channel of the band in ascending RF order.
std::vector<int> band_channels(const ListenBand& band);

// Exact channel label: "CH n" for a CB, PMR446 or marine channel (marine
// duplex channels add "ship"/"coast"; AIS 1/2), "CH 132.010" style names
// for 8.33 kHz airband carriers, or "<kHz> kHz" for an aligned channel in a
// regular band. Off-grid or out-of-band frequencies return "".
// Every returned name is at most 12 characters.
std::string channel_name(const ListenBand& band, int hz);

} // namespace zdx
