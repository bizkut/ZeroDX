#pragma once

#include "core/iq.hpp"
#include "core/types.hpp"
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace zdx {

enum class Source { Kiwi, KiwiIQ, Spy, Usb, RtlTcp, Replay };
enum class Policy { Auto, PreferLocal, LocalOnly, RemoteOnly };
struct Receiver {
    Source source = Source::Kiwi;
    std::string id, name, host; // stable ID, display label, host/device/file
    int port = 0;
    int64_t low = 0, high = 30000000; // usable RF limits after upconversion
    bool available = true, hf_verified = true, favorite = false;
    int capacity = 1, session_seconds = 0;
    std::optional<double> lat, lon;
    std::string antenna, region;
    RtlConfig rtl{0,240000,0,0,{}};
    int offset = 0;
    bool public_directory = false;
    bool idle = false; // public directory listing currently has no clients
    std::optional<bool> can_control;
    int64_t center = 0, bandwidth = 0;
    int64_t advertised_low = 0, advertised_high = 0;
    bool allow_hunt = false; // saved operator-authorized network profile only
    int itu_region = 0;
    std::string device; // SpyServer deviceType, e.g. "AirspyHF+"
};
// RTL-SDR tuners receive from 24 MHz by themselves. Below that a saved profile
// must declare direct sampling or an upconverter.
constexpr int rtl_native_low = 24'000'000;
inline bool rtl_native_only(const Receiver& r) {
    return (r.source == Source::Usb || r.source == Source::RtlTcp) && !r.hf_verified;
}
constexpr int usb_high = 3100; // Kiwi audio and UsbDemod use 100..3100 Hz above the dial.
// A restricted SpyServer allows IQ centers (the dial) only in this range;
// dial plus audio must fit the receiver's limits.
inline void limit_to_window(Receiver& r, int64_t min_center, int64_t max_center) {
    r.low = std::max(r.low, min_center);
    r.high = std::min(r.high, max_center + usb_high);
}
// Airspy HF+ servers advertise 0-1.7 GHz; the hardware tunes up to 31 MHz
// and 60-260 MHz only.
inline bool tunable(const Receiver& r, int64_t low, int64_t high) {
    if (low < r.low || high > r.high) return false;
    if (r.device == "AirspyHF+") return high <= 31'000'000 || (low >= 60'000'000 && high <= 260'000'000);
    return true;
}
struct Request {
    Mode mode = Mode::FT8;
    Policy policy = Policy::Auto;
    int dial = 0; // 0 = auto band
    std::string locked, region; // empty = unrestricted
};
struct Candidate {
    Receiver receiver;
    int dial = 0;
    std::string reason;
    int cw_tone = 700; // audio offset selected for this session, not an RF retune
    // Data modes chosen by V ID: the decoder's audio tone and FSK polarity
    // measured on the signal (0: the mode's standard tone).
    int data_tone = 0;
    bool data_reverse = false;
};
struct HistoryEntry {
    std::string id;
    Mode mode;
    int dial;
    int64_t utc;
    int seconds, messages, stations;
    bool failed;
};
struct Directory {
    std::vector<Receiver> entries;
    int64_t refreshed = 0;
    std::string error;
};

// Directory operations run outside the display thread. No secrets in cache.
Directory refresh_airspy(const std::filesystem::path& cache, std::stop_token stop);
std::vector<Receiver> parse_airspy(std::string_view json);
// The KiwiSDR public list (kiwisdr.com/public) as published for map makers:
// `var kiwisdr_com = [ {...}, ... ];` from rx.skywavelinux.com (HTTPS), or
// rx.linkfanel.net when that fails. Active, online receivers
// with a free channel and a public http host only.
Directory refresh_kiwi(const std::filesystem::path& cache, std::stop_token stop);
std::vector<Receiver> parse_kiwi(std::string_view script);
std::vector<Receiver> load_profiles(const std::filesystem::path& file);
std::vector<Receiver> discover_usb();
std::vector<Candidate> rank(const Request& request, const std::vector<Receiver>& receivers,
                            const std::vector<HistoryEntry>& history, int64_t utc);
// AUTO and DX Hunter dials, best cold-start choices first.
std::vector<int> frequencies(Mode mode);
// frequencies() followed by manual-only dials (60 m, 6 m, 2 m) for Home's band list.
std::vector<int> manual_frequencies(Mode mode);

} // namespace zdx
