#include "core/discovery.hpp"
#include "core/listen.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace zdx;

namespace {
constexpr int64_t midnight = 1710892800; // 2024-03-20 UTC
constexpr int64_t noon = midnight + 43200;
constexpr int ft8_20m = 14'074'000, ft8_40m = 7'074'000;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void first(const std::vector<Candidate>& pairs, std::string_view id, int dial, const char* message) {
    require(!pairs.empty() && pairs.front().receiver.id == id && pairs.front().dial == dial, message);
}

void clock_and_presets() {
    Receiver equator{.id = "equator", .lat = 0, .lon = 0};
    const std::array modes{Mode::FT8, Mode::FT4, Mode::JS8, Mode::CW, Mode::WSPR};
    // Known USB dials (CW puts the 20/40 m activity centers at 700 Hz).
    const std::array daytime{ft8_20m, 14'080'000, 14'078'000, 14'059'300, 14'095'600};
    const std::array nighttime{ft8_40m, 7'047'500, 7'078'000, 7'029'300, 7'038'600};
    for (size_t i = 0; i < modes.size(); ++i) {
        const auto dials = frequencies(modes[i]);
        const auto day = rank({.mode = modes[i]}, {equator}, {}, noon);
        const auto night = rank({.mode = modes[i]}, {equator}, {}, midnight);
        first(day, equator.id, daytime[i], "wrong daylight mode dial");
        first(night, equator.id, nighttime[i], "wrong nighttime mode dial");
        require(day.size() > 1 && day.size() == dials.size() && night.size() == dials.size() &&
                day[1].dial == nighttime[i] && night[1].dial == daytime[i],
                "missed the alternate band or emitted an invalid preset");
        require(std::ranges::all_of(day, [](const Candidate& pair) {
            return !pair.reason.empty() && pair.reason.size() <= 30;
        }), "ranking explanation does not fit");
    }
    auto east = equator;
    east.lon = 179;
    first(rank({}, {east}, {}, noon), east.id, ft8_40m, "ignored antenna longitude");
    east.lon.reset();
    first(rank({}, {east}, {}, midnight), east.id, ft8_20m, "unknown location did not default to 20 m");
    auto polar = equator;
    polar.lat = 78;
    first(rank({}, {polar}, {}, 1718928000), polar.id, ft8_20m, "ignored polar summer daylight");
}

// Data modes rank published service frequencies; the dial sits below by the
// decoder's audio offset, and only receivers that cover the channel qualify.
void data_modes() {
    const Receiver kiwi{.id = "kiwi", .lat = 50, .lon = 4};
    // Disjoint ranges: an R820T Spy from 24 MHz would also cover 10 m.
    Receiver vhf{.source = Source::Spy, .id = "vhf", .lat = 50, .lon = 4};
    vhf.low = 30'000'000;
    vhf.high = 1'700'000'000;
    const std::vector receivers{kiwi, vhf};
    auto rf = [](Mode mode, const Candidate& pair) { return pair.dial + data_offset(mode); };
    auto has = [&](Mode mode, int hz) {
        const auto dials = frequencies(mode);
        return std::ranges::find(dials, hz - data_offset(mode)) != dials.end();
    };
    require(has(Mode::NAVTEX, 518'000) && has(Mode::NAVTEX, 490'000) && has(Mode::NAVTEX, 4'209'500),
            "NAVTEX channels missing");
    require(has(Mode::Fax, 7'880'000) && has(Mode::NCDXF, 14'100'000) && has(Mode::SSTV, 14'230'000) &&
            has(Mode::APRS, 144'800'000) && has(Mode::ACARS, 131'725'000) && has(Mode::HFDL, 8'977'000),
            "published data channels missing");
    for (Mode mode : mode_order) {
        if (weak_signal(mode)) continue;
        const auto dials = frequencies(mode);
        require(!dials.empty() && dials.size() <= 32, "data mode without presets or over the evidence limit");
        const auto pairs = rank({.mode = mode}, receivers, {}, noon);
        require(!pairs.empty(), "no receiver for a data mode");
        for (const auto& pair : pairs) {
            const bool hf = rf(mode, pair) < 30'000'000;
            require(pair.receiver.id == (hf ? "kiwi" : "vhf"), "data channel paired with a receiver that cannot tune it");
        }
    }
    // 518 kHz NAVTEX is outside every amateur band and still ranked.
    const auto navtex = rank({.mode = Mode::NAVTEX}, {kiwi}, {}, noon);
    require(std::ranges::any_of(navtex, [&](const Candidate& p) { return rf(Mode::NAVTEX, p) == 518'000; }),
            "NAVTEX 518 kHz dropped by the amateur band filter");
}

void selection() {
    const Receiver a{.id = "a", .lat = 0, .lon = 0};
    const Receiver b{.id = "b", .lat = 0, .lon = 0};
    const std::vector receivers{a, b, a}; // saved profile can also be advertised
    const auto n = frequencies(Mode::FT8).size();
    auto pairs = rank({}, receivers, {}, noon);
    require(pairs.size() == 2 * n, "AUTO/AUTO lost pairs or duplicated an advertised profile");
    first(pairs, a.id, ft8_20m, "AUTO/AUTO did not prioritize the daylight band");
    pairs = rank({.dial = ft8_40m + 25}, receivers, {}, noon);
    require(pairs.size() == 2 && std::ranges::all_of(pairs, [](const Candidate& p) {
        return p.dial == ft8_40m + 25;
    }), "fixed/AUTO replaced the explicit dial or duplicated a receiver");
    pairs = rank({.locked = b.id}, receivers, {}, midnight);
    require(pairs.size() == n && std::ranges::all_of(pairs, [](const Candidate& p) {
        return p.receiver.id == "b";
    }), "AUTO/LOCK included another receiver or lost bands");
    first(pairs, b.id, ft8_40m, "AUTO/LOCK did not prioritize the nighttime band");
    pairs = rank({.dial = ft8_20m, .locked = b.id}, receivers, {}, midnight);
    require(pairs.size() == 1, "fixed/LOCK attempted more than one pair");
    first(pairs, b.id, ft8_20m, "fixed/LOCK changed receiver or dial");
    require(rank({.locked = "missing"}, receivers, {}, noon).empty(), "missing LOCK fell back to AUTO");
}

void history() {
    const Receiver a{.id = "a", .lat = 0, .lon = 0};
    const Receiver b{.id = "b", .lat = 0, .lon = 0};
    const std::vector receivers{a, b};
    HistoryEntry good{b.id, Mode::FT8, ft8_40m, noon - 60, 60, 6, 3, false};
    first(rank({}, receivers, {good}, noon), b.id, ft8_40m, "recent decodes did not override daylight");
    first(rank({.dial = ft8_20m}, receivers, {good}, noon), a.id, ft8_20m, "activity leaked into another dial");
    first(rank({.mode = Mode::JS8, .dial = ft8_40m}, receivers, {good}, noon), a.id, ft8_40m,
          "activity leaked into another mode");
    first(rank({.locked = a.id}, receivers, {good}, noon), a.id, ft8_20m, "activity leaked into another receiver");

    auto older = good;
    older.id = a.id;
    older.utc = noon - 86400;
    first(rank({}, receivers, {older, good}, noon), b.id, ft8_40m, "older rates outranked fresh equal rates");
    auto different_window = good;
    different_window.utc = noon - 18 * 3600;
    first(rank({}, receivers, {older, different_window}, noon), a.id, ft8_40m,
          "ignored similar UTC-window evidence");
    auto sparse = good;
    sparse.id = a.id;
    sparse.seconds = 600;
    sparse.messages = 12;
    sparse.stations = 6;
    first(rank({}, receivers, {sparse, good}, noon), b.id, ft8_40m, "ranked raw counts instead of observed rates");
    good.utc = noon - 7 * 86400;
    first(rank({}, {b}, {good}, noon), b.id, ft8_20m, "stale observation overrode daylight");
    good.utc = noon + 60;
    first(rank({}, receivers, {good}, noon), a.id, ft8_20m, "future observation biased ranking");

    const HistoryEntry failed{b.id, Mode::FT4, 14'080'000, noon - 5, 0, 0, 0, true};
    require(rank({.locked = b.id}, receivers, {failed}, noon).empty(), "AUTO/LOCK bypassed cooldown");
    const auto single = rank({.dial = ft8_20m, .locked = b.id}, receivers, {failed}, noon);
    require(single.size() == 1, "fixed/LOCK did not permit immediate operator retry");
    first(single, b.id, ft8_20m, "fixed/LOCK retry changed receiver or dial");
    auto fixed = rank({.dial = ft8_20m}, receivers, {failed}, noon);
    require(fixed.size() == 1 && fixed.front().receiver.id == a.id, "failed receiver retried on a different dial");
    first(rank({.locked = b.id}, receivers, {failed}, noon + 600), b.id, ft8_20m, "cooldown did not expire");
    const HistoryEntry recovered{b.id, Mode::FT8, ft8_20m, noon - 1, 15, 0, 0, false};
    first(rank({.locked = b.id}, receivers, {recovered, failed}, noon), b.id, ft8_20m,
          "valid quiet capture did not clear an older transport failure");
}

void policy_and_limits() {
    Receiver usb{.source = Source::Usb, .id = "usb"};
    const Receiver remote{.source = Source::RtlTcp, .id = "remote"};
    const Receiver replay{.source = Source::Replay, .id = "replay"};
    const std::vector receivers{remote, usb, replay};
    const HistoryEntry good{remote.id, Mode::FT8, ft8_20m, noon - 60, 60, 6, 4, false};
    const auto automatic = rank({.dial = ft8_20m}, receivers, {good}, noon);
    require(automatic.size() == 2, "Replay entered AUTO or an eligible live source was excluded");
    first(automatic, remote.id, ft8_20m, "AUTO did not honor activity across sources");
    const auto prefer = rank({.policy = Policy::PreferLocal, .dial = ft8_20m}, receivers, {good}, noon);
    require(prefer.size() == 2, "Prefer local removed network fallback");
    first(prefer, usb.id, ft8_20m, "Prefer local did not put USB first");
    const auto local = rank({.policy = Policy::LocalOnly, .dial = ft8_20m}, receivers, {good}, noon);
    require(local.size() == 1 && local.front().receiver.id == usb.id, "USB-only included a non-USB source");
    const auto network = rank({.policy = Policy::RemoteOnly, .dial = ft8_20m}, receivers, {}, noon);
    require(network.size() == 1 && network.front().receiver.id == remote.id, "Remote only included an offline source");
    require(rank({.policy = Policy::LocalOnly, .dial = ft8_20m, .locked = remote.id}, receivers, {}, noon).empty(),
            "explicit dial bypassed the source policy or unlocked the receiver");
    first(rank({.dial = ft8_20m, .locked = replay.id}, receivers, {}, noon), replay.id, ft8_20m,
          "explicit Replay lock was excluded");

    Receiver spy{.source = Source::Spy, .id = "spy", .low = ft8_20m, .high = ft8_20m + 3099, .region = "EU"};
    require(rank({.dial = ft8_20m, .locked = spy.id}, {spy}, {}, noon).empty(), "tuning exceeded the USB RF window");
    ++spy.high;
    const auto narrow = rank({}, {spy}, {}, midnight);
    require(narrow.size() == 1 && narrow.front().dial == ft8_20m, "band limits suppressed the only usable preset");
    ++spy.low;
    require(rank({}, {spy}, {}, noon).empty(), "tuned below receiver range");
    --spy.low;
    require(rank({.region = "NA"}, {spy}, {}, noon).empty(), "ignored explicit region restriction");
    spy.bandwidth = 6000;
    require(rank({}, {spy}, {}, noon).empty(), "insufficient advertised Spy IQ bandwidth entered AUTO");
    spy.bandwidth = 0;
    // A live window a restricted server reports narrows its directory
    // coverage: 20 m FT8 still fits, RTTY's 14.080 MHz no longer does.
    Receiver wide{.source = Source::Spy, .id = "spy:wide", .low = 10'000, .high = 30'000'000};
    require(!rank({.mode = Mode::RTTY, .dial = 14'080'000}, {wide}, {}, noon).empty(), "unrestricted Spy refused RTTY");
    limit_to_window(wide, 14'060'000, 14'078'000);
    require(!rank({.dial = ft8_20m}, {wide}, {}, noon).empty(), "live window refused a dial inside it");
    require(rank({.mode = Mode::RTTY, .dial = 14'080'000}, {wide}, {}, noon).empty() &&
            rank({.mode = Mode::RTTY}, {wide}, {}, noon).empty(), "live window allowed RTTY outside it");
    spy.available = false;
    require(rank({.dial = ft8_20m, .locked = spy.id}, {spy}, {}, noon).empty(), "LOCK bypassed availability");

    usb.hf_verified = false;
    usb.high = 60'000'000;
    require(rank({}, {usb}, {}, noon).empty(), "unverified RTL HF path entered AUTO");
    first(rank({.dial = 50'000'000}, {usb}, {}, noon), usb.id, 50'000'000, "HF verification blocked a VHF dial");
    // Chosen, it uses the bands its tuner reaches by itself: 12, 10 and 6 m.
    usb.low = 24'000'000;
    for (const Request& chosen : {Request{.locked = usb.id}, Request{.policy = Policy::LocalOnly}}) {
        const auto pairs = rank(chosen, {usb}, {}, noon);
        require(pairs.size() == 4 && pairs[0].dial == 24'915'000 && pairs[1].dial == 28'074'000 &&
                    pairs[2].dial == 50'313'000 && pairs[3].dial == 50'323'000,
                "chosen RTL dongle does not start FT8 on its own bands");
    }
    first(rank({.dial = 28'074'000}, {usb}, {}, noon), usb.id, 28'074'000, "10 m blocked on an RTL dongle");
    require(rank({.dial = ft8_20m, .locked = usb.id}, {usb}, {}, noon).empty(), "20 m offered without an HF path");
    require(std::ranges::none_of(rank({.locked = spy.id}, {[] { Receiver r; r.source = Source::Spy; r.id = "spy"; r.high = 1'000'000'000; return r; }()}, {}, noon),
                                 [](const Candidate& c) { return c.dial > 30'000'000; }), "manual bands joined AUTO");
    usb.low = 0;
    usb.hf_verified = true;
    usb.rtl.rate = 6000;
    require(rank({.dial = ft8_20m}, {usb}, {}, noon).empty(), "insufficient IQ bandwidth entered AUTO");
}
void manual_bands() {
    // 60 m, 6 m and 2 m are offered manually but never join AUTO or Hunter.
    for (auto mode : mode_order) {
        const auto automatic = frequencies(mode), manual = manual_frequencies(mode);
        require(std::equal(automatic.begin(), automatic.end(), manual.begin()), "manual list does not start with AUTO dials");
        for (int vhf : {50'313'000, 144'174'000, 5'357'000})
            require(std::ranges::find(automatic, vhf) == automatic.end(), "new band joined AUTO");
    }
    const auto ft8 = manual_frequencies(Mode::FT8);
    for (int dial : {5'357'000, 50'313'000, 144'174'000})
        require(std::ranges::find(ft8, dial) != ft8.end(), "FT8 manual band missing");
    const auto fast = manual_frequencies(Mode::JS8Fast);
    require(std::ranges::find(fast, 144'178'000) != fast.end(), "JS8 speeds share the JS8 dials");
    require(std::ranges::none_of(manual_frequencies(Mode::JS8), [](int hz) { return hz > 5'000'000 && hz < 5'500'000; }),
            "JS8 60 m dial without a published convention");

    // 6 m needs a receiver that really tunes 50 MHz: not Kiwi, not an Airspy HF+.
    Receiver kiwi{.id = "kiwi", .lat = 0, .lon = 0};
    Receiver hfplus{.source = Source::Spy, .id = "hf+", .low = 0, .high = 1'700'000'000, .lat = 0, .lon = 0};
    hfplus.device = "AirspyHF+";
    Receiver rtl = hfplus;
    rtl.id = "rtl-spy";
    rtl.device = "RTL-SDR";
    rtl.low = 24'000'000;
    const std::vector all{kiwi, hfplus, rtl};
    auto six = rank({.mode = Mode::FT8, .dial = 50'313'000}, all, {}, noon);
    require(six.size() == 1 && six.front().receiver.id == "rtl-spy", "6 m offered on an HF-only receiver");
    auto two = rank({.mode = Mode::FT4, .dial = 144'170'000}, all, {}, noon);
    require(two.size() == 2, "2 m not offered on Airspy HF+ VHF and RTL");
    require(rank({.mode = Mode::FT8, .dial = 5'357'000}, all, {}, noon).size() == 2, "60 m not offered on HF receivers");
}
} // namespace

int main() {
    clock_and_presets();
    data_modes();
    manual_bands();
    selection();
    history();
    policy_and_limits();
    std::cout << "Receiver policies, candidate scope, UTC hints, and activity history passed\n";
}
