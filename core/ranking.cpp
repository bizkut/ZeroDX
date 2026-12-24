#include "core/discovery.hpp"
#include "core/listen.hpp"
#include "core/station.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cmath>
#include <numbers>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace zdx {
namespace {
// USB dial frequencies, ordered with the 20 m and 40 m cold-start choices
// first. CW dials put the activity center at a 700 Hz listening pitch.
using Presets = std::array<int, 9>;
constexpr Presets ft8{14'074'000, 7'074'000, 10'136'000, 18'100'000, 21'074'000,
                      24'915'000, 28'074'000, 3'573'000, 1'840'000};
constexpr std::array ft4{14'080'000, 7'047'500, 10'140'000, 18'104'000, 21'140'000,
                         24'919'000, 28'180'000, 3'575'000};
constexpr Presets js8{14'078'000, 7'078'000, 10'130'000, 18'104'000, 21'078'000,
                      24'922'000, 28'078'000, 3'578'000, 1'842'000};
constexpr Presets cw{14'059'300, 7'029'300, 10'115'300, 18'095'300, 21'059'300,
                     24'905'300, 28'059'300, 3'559'300, 1'809'300};
constexpr Presets wspr{14'095'600, 7'038'600, 10'138'700, 18'104'600, 21'094'600,
                       24'924'600, 28'124'600, 3'568'600, 1'836'600};

// Manual-only dials, never part of AUTO or DX Hunter until each passes live
// validation. Sources: WSJT-X 2b9d654 models/FrequencyList.cpp (6 m, 2 m),
// JS8Call a7ff1be FrequencyList.cpp (JS8 50.318/144.178), ARRL 60 m FAQ
// (Feb 2026: the WRC-15 5351.5-5366.5 kHz segment, FT8 on 5357 kHz worldwide).
// WSPR 60 m: 5364.7 kHz in the WRC-15 segment, 5287.2 kHz national
// allocations (e.g. UK). WSPR 50.293 MHz is the WSJT-X Region 2/3 entry.
// No JS8 60 m dial is published; JS8 has none here.
constexpr int ft8_extra[]{5'357'000, 50'313'000, 50'323'000, 144'174'000};
constexpr int ft4_extra[]{50'318'000, 144'170'000};
constexpr int js8_extra[]{50'318'000, 144'178'000};
// WSPR 2200 m and 630 m dials (136.0 and 474.2 kHz) are WSJT-X 2b9d654
// entries for all regions; signals sit about 1.5 kHz above the dial.
constexpr int wspr_extra[]{136'000, 474'200, 5'364'700, 5'287'200, 50'293'000, 144'489'000};

std::span<const int> extras(Mode mode) {
    switch (mode) {
    case Mode::FT8: return ft8_extra;
    case Mode::FT4: return ft4_extra;
    case Mode::JS8: case Mode::JS8Slow: case Mode::JS8Fast: case Mode::JS8Turbo: return js8_extra;
    case Mode::WSPR: return wspr_extra;
    default: return {};
    }
}

// Data modes. Amateur modes list USB dials (the decoder's tone sets the
// audio offset); services list the published RF and convert with
// data_offset() below.
// RTTY and PSK: IARU/ARRL band-plan activity centers.
constexpr int rtty[]{14'080'000, 7'040'000, 21'080'000, 3'580'000, 28'080'000, 10'140'000};
constexpr int psk[]{14'070'000, 7'040'000, 7'070'000, 3'580'000, 10'142'000, 18'100'000, 21'070'000,
                    24'920'000, 28'120'000};
// NAVTEX 518 kHz international, 490 kHz national, 4209.5 kHz HF (ITU RR
// Appendix 15; IMO NAVTEX Manual).
constexpr int navtex[]{518'000, 490'000, 4'209'500};
// Maritime safety information by narrow-band direct printing (RR Appendix 15).
constexpr int sitor[]{8'416'500, 4'210'000, 6'314'000, 12'579'000, 16'806'500, 19'680'500, 22'376'000, 26'100'500};
// DSC distress and safety calling (RR Appendix 15).
constexpr int dsc[]{2'187'500, 4'207'500, 6'312'000, 8'414'500, 12'577'000, 16'804'500};
// NCDXF/IARU International Beacon Project, 3-minute cycle.
constexpr int ncdxf[]{14'100'000, 18'110'000, 21'150'000, 24'930'000, 28'200'000};
// SSTV calling dials (USB).
constexpr int sstv[]{14'230'000, 14'233'000, 7'171'000, 3'845'000, 3'735'000, 21'340'000, 28'680'000};
// HF weather fax assigned frequencies: DWD Pinneberg, NOAA Boston (NMF) and
// Point Reyes (NMC), JMA Tokyo (JMH), Australia (VMC).
constexpr int fax[]{7'880'000, 13'882'500, 3'855'000, 4'235'000, 6'340'500, 9'110'000, 12'750'000,
                    4'346'000, 8'682'000, 12'786'000, 17'151'200, 22'527'000, 3'622'500, 7'795'000,
                    13'988'500, 5'100'000, 11'030'000, 13'920'000};
// APRS (APRS.org and national band plans) and VHF ACARS channels.
constexpr int aprs[]{144'390'000, 144'800'000, 145'175'000, 144'575'000, 144'640'000, 144'660'000,
                     144'930'000, 145'825'000};
constexpr int acars[]{131'550'000, 131'725'000, 131'825'000, 131'525'000, 131'125'000, 130'025'000,
                      130'425'000, 130'450'000, 129'125'000, 131'450'000, 131'475'000, 136'900'000};

// HFDL ground-station channels from dumphfdl's systable.conf: frequencies
// shared by several stations and the busiest ones first, Hat Yai's full set.
constexpr int hfdl[]{10'081'000, 8'927'000, 13'276'000, 17'919'000, 11'384'000, 8'942'000, 6'559'000,
                     5'508'000, 21'934'000, 13'270'000, 10'066'000, 8'825'000, 6'535'000, 17'928'000,
                     21'949'000, 11'387'000, 6'661'000, 5'652'000, 8'977'000, 5'720'000, 6'712'000,
                     13'312'000, 6'646'000, 13'321'000, 8'834'000, 5'547'000, 6'532'000, 8'843'000,
                     13'342'000, 8'939'000, 17'916'000, 11'348'000};
std::span<const int> data_rf(Mode mode) {
    switch (mode) {
    case Mode::RTTY: return rtty;
    case Mode::PSK31: case Mode::PSK63: case Mode::PSK125: return psk;
    case Mode::NAVTEX: return navtex;
    case Mode::SitorB: return sitor;
    case Mode::DSC: return dsc;
    case Mode::NCDXF: return ncdxf;
    case Mode::SSTV: return sstv;
    case Mode::Fax: return fax;
    case Mode::APRS: return aprs;
    case Mode::ACARS: return acars;
    case Mode::HFDL: return hfdl;
    default: return {};
    }
}

std::vector<int> presets(Mode mode) {
    switch (mode) {
    case Mode::FT8: return {ft8.begin(), ft8.end()};
    case Mode::FT4: return {ft4.begin(), ft4.end()};
    case Mode::JS8: case Mode::JS8Slow: case Mode::JS8Fast: case Mode::JS8Turbo: return {js8.begin(), js8.end()}; // shared dials
    case Mode::CW: return {cw.begin(), cw.end()};
    case Mode::WSPR: return {wspr.begin(), wspr.end()};
    default: break;
    }
    std::vector<int> out;
    for (int rf : data_rf(mode)) out.push_back(rf - data_offset(mode));
    return out;
}
constexpr size_t max_presets = 32;

constexpr int day = 24 * 60 * 60;
constexpr int half_life = 6 * 60 * 60;
constexpr int window_half_life = 3 * 60 * 60;
constexpr int history_age = 2 * day;
constexpr int cooldown = 60;
constexpr double minimum_activity = 1. / 16;

enum class Light { Unknown, Day, Night };

struct Sun {
    double utc_angle, sin_declination, cos_declination;

    explicit Sun(int64_t utc) {
        using namespace std::chrono;
        const sys_seconds instant{seconds{utc}};
        const auto midnight = floor<days>(instant);
        const auto year = year_month_day{midnight}.year();
        const double fraction = (instant - midnight).count() / double(day);
        // NOAA's fractional-year approximation (no local timezone or DST).
        const double g = 2 * std::numbers::pi / (year.is_leap() ? 366 : 365) *
                         ((midnight - sys_days{year / January / 1}).count() + fraction - .5);
        const double s = std::sin(g), c = std::cos(g);
        const double s2 = 2 * s * c, c2 = c * c - s * s;
        const double equation = 229.18 * (.000075 + .001868 * c - .032077 * s - .014615 * c2 - .040849 * s2);
        const double declination = .006918 - .399912 * c + .070257 * s - .006758 * c2 + .000907 * s2
                                   - .002697 * (c2 * c - s2 * s) + .00148 * (s2 * c + c2 * s);
        utc_angle = 360 * fraction + equation / 4 - 180;
        sin_declination = std::sin(declination);
        cos_declination = std::cos(declination);
    }

    Light at(const Receiver& r) const {
        if (!r.lat || !r.lon || !std::isfinite(*r.lat) || !std::isfinite(*r.lon) ||
            std::abs(*r.lat) > 90 || std::abs(*r.lon) > 180) return Light::Unknown;
        constexpr double rad = std::numbers::pi / 180;
        const double lat = *r.lat * rad;
        const double sin_elevation = std::sin(lat) * sin_declination +
            std::cos(lat) * cos_declination * std::cos((utc_angle + *r.lon) * rad);
        return sin_elevation > -.01454 ? Light::Day : Light::Night; // apparent sunrise at -0.833 degrees
    }
};

bool eligible(const Receiver& r, const Request& req) {
    if (!r.available || (!req.locked.empty() && req.locked != r.id) ||
        (!req.region.empty() && req.region != r.region)) return false;
    if (r.source == Source::Replay && req.locked.empty()) return false;
    if (req.policy == Policy::LocalOnly && r.source != Source::Usb) return false;
    if (req.policy == Policy::RemoteOnly && (r.source == Source::Usb || r.source == Source::Replay)) return false;
    if (r.source == Source::Spy) return !r.bandwidth || r.bandwidth >= sample_rate;
    if (r.source != Source::Usb && r.source != Source::RtlTcp) return true;
    const auto rate = r.rtl.rate;
    return rate >= 10'000 && rate <= sample_rate * 256;
}

bool covers(const Receiver& r, int dial, Mode mode) {
    if (const auto t = data_tuning(mode, dial)) return listen_compatible(r, *t, data_tap(mode));
    if (dial <= 0 || !tunable(r, dial, int64_t{dial} + usb_high)) return false;
    return !rtl_native_only(r) || dial >= rtl_native_low;
}

struct Observations {
    double seconds = 0, decoded = 0, stations = 0;
    double worked = 0, failed = 0;
};

struct Evidence {
    std::array<Observations, max_presets> bands{};
    std::bitset<max_presets> emitted;
    unsigned latest_age = history_age;
    bool latest_failed = false;
};

struct Trial {
    const Receiver* receiver;
    Evidence* evidence;
    size_t index;
    bool local_first;
    Light light;
    int priority;
    double activity, stations, reliability;

    auto score() const {
        return std::tuple{local_first, activity, stations, reliability, -priority,
                          receiver->favorite, receiver->capacity};
    }

    const char* reason(bool explicit_dial) const {
        if (local_first) return "Prefer local USB";
        if (activity > 0) return "Recent decodes";
        if (explicit_dial) return "Fixed dial";
        if (reliability > 0) return "Reliable stream";
        if (priority != 0) return "Band preset";
        switch (light) {
        case Light::Day: return "Daylight 20 m";
        case Light::Night: return "Night 40 m";
        case Light::Unknown: return "Default 20 m";
        }
        return "Band preset";
    }
};
} // namespace

std::vector<int> frequencies(Mode mode) { return presets(mode); }

std::vector<int> manual_frequencies(Mode mode) {
    auto out = frequencies(mode);
    const auto more = extras(mode);
    out.insert(out.end(), more.begin(), more.end());
    return out;
}

std::vector<Candidate> rank(const Request& req, const std::vector<Receiver>& receivers,
                            const std::vector<HistoryEntry>& history, int64_t utc) {
    // Manual-only dials follow the AUTO ones.
    const auto all = manual_frequencies(req.mode);
    const size_t automatic = presets(req.mode).size();
    if (all.size() > max_presets) throw std::logic_error("too many presets for one mode");
    const auto dials = req.dial ? std::span<const int>(&req.dial, 1) : std::span<const int>(all);
    const bool manual = req.dial && !req.locked.empty();
    std::unordered_map<std::string_view, Evidence> evidence;
    std::vector<Trial> trials;
    std::optional<Sun> sun;
    if (!req.dial) sun.emplace(utc);
    for (const auto& receiver : receivers) {
        if (!eligible(receiver, req)) continue;
        const auto light = sun ? sun->at(receiver) : Light::Unknown;
        Evidence* entry = nullptr;
        for (size_t i = 0; i < dials.size(); ++i) {
            if (!covers(receiver, dials[i], req.mode)) continue;
            if (!req.dial && weak_signal(req.mode)) {
                // An RTL-SDR without an HF path hears only 10 m and up, mostly
                // quiet bands: AUTO uses it when chosen, and then on 6 m and 2 m too.
                const bool native = rtl_native_only(receiver);
                if (native ? req.locked.empty() && req.policy != Policy::LocalOnly : i >= automatic) continue;
            }
            // Amateur dials must lie in the receiver's ITU region allocation;
            // service frequencies (NAVTEX, fax, ACARS...) are not amateur bands.
            if (!req.dial && weak_signal(req.mode) && receiver.itu_region &&
                !band_meters(dials[i], receiver.itu_region)) continue;
            if (!entry) entry = &evidence.try_emplace(receiver.id).first->second;
            const auto priority = int(i < 2 && light == Light::Night ? 1 - i : i);
            trials.push_back({&receiver, entry, i, req.policy == Policy::PreferLocal && receiver.source == Source::Usb,
                              light, priority, 0, 0, 0});
        }
    }
    if (trials.empty()) return {};

    for (const auto& row : history) {
        if (row.utc > utc) continue;
        const auto age = uint64_t(utc) - uint64_t(row.utc);
        if (age >= history_age) continue;
        const auto entry = evidence.find(row.id);
        if (entry == evidence.end()) continue;
        auto& receiver = entry->second;
        // Transport failure cools down the receiver regardless of the last
        // attempted dial or mode; subsequent successful capture clears it.
        if ((row.failed || row.seconds > 0) && (age < receiver.latest_age ||
                (age == receiver.latest_age && row.failed))) {
            receiver.latest_age = unsigned(age);
            receiver.latest_failed = row.failed;
        }
        if (row.mode != req.mode) continue;
        const auto dial = std::find(dials.begin(), dials.end(), row.dial);
        if (dial == dials.end() || (!row.failed && row.seconds <= 0)) continue;
        auto& pair = receiver.bands[dial - dials.begin()];
        const auto clock_delta = age % day;
        const auto window = std::min(clock_delta, day - clock_delta);
        const double weight = std::exp2(-double(age) / half_life - double(window) / window_half_life);
        if (row.failed) {
            pair.failed += weight;
        } else {
            pair.worked += weight;
            pair.seconds += weight * row.seconds;
            pair.decoded += weight * row.messages;
            pair.stations += weight * row.stations;
        }
    }

    if (!manual)
        std::erase_if(trials, [](const Trial& t) {
            return t.evidence->latest_failed && t.evidence->latest_age < cooldown;
        });
    for (auto& t : trials) {
        const auto& stats = t.evidence->bands[t.index];
        // A minute of prior exposure keeps one short sample from dominating a
        // well-observed pair. Negligible activity falls back to the cold start.
        const double minutes = (stats.seconds + 60) / 60;
        const double activity = (stats.decoded + stats.stations) / minutes;
        if (activity >= minimum_activity) {
            t.activity = activity;
            t.stations = stats.stations / minutes;
        }
        t.reliability = (stats.worked - stats.failed) / (1 + stats.worked + stats.failed);
    }
    std::sort(trials.begin(), trials.end(), [](const Trial& a, const Trial& b) {
        if (a.score() != b.score()) return a.score() > b.score();
        return std::tie(a.receiver->id, a.index) < std::tie(b.receiver->id, b.index);
    });

    std::vector<Candidate> out;
    out.reserve(trials.size());
    for (const auto& t : trials) {
        if (t.evidence->emitted.test(t.index)) continue;
        t.evidence->emitted.set(t.index);
        out.push_back({*t.receiver, dials[t.index], t.reason(req.dial != 0)});
    }
    return out;
}
} // namespace zdx
