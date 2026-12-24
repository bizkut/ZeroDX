#include "core/scan.hpp"
#include "fake_rtl_tcp.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <map>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>

using namespace zdx;

namespace {
void require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }

// One AM station: carrier amplitude relative to unit noise power per complex sample.
struct Station { int hz; double carrier; };

struct Air {
    std::vector<Station> stations;
    int rate = 48000;         // granted complex samples/s
    double dc = 0;            // receiver DC spike amplitude at the stream center
    unsigned seed = 1;
    std::vector<int> centers;
    ScanCapture capture() {
        return [this](int center, int, IqSink sink) {
            centers.push_back(center);
            std::mt19937 rng(seed + centers.size());
            std::normal_distribution<float> noise(0, float(std::sqrt(0.5)));
            std::vector<IQ> block(2048);
            for (uint32_t seq = 0, n = 0;; ++seq) {
                for (auto& s : block) {
                    const double t = double(n++) / rate;
                    std::complex<double> v{noise(rng) + dc, noise(rng)};
                    for (const auto& st : stations) {
                        const double off = st.hz - center;
                        if (std::abs(off) > rate / 2.0) continue;
                        // 80% speech-like modulation from two tones.
                        const double env = 1 + 0.5 * std::sin(2 * std::numbers::pi * 400 * t) +
                                           0.3 * std::sin(2 * std::numbers::pi * 1700 * t);
                        v += st.carrier * env * std::polar(1.0, 2 * std::numbers::pi * off * t);
                    }
                    s = IQ(float(v.real()), float(v.imag()));
                }
                if (!sink(seq, rate, block)) return;
            }
        };
    }
};

std::vector<int> mw10() { std::vector<int> v; for (int hz = 530000; hz <= 1710000; hz += 10000) v.push_back(hz); return v; }
std::vector<int> sw49() { std::vector<int> v; for (int hz = 5900000; hz <= 6200000; hz += 5000) v.push_back(hz); return v; }

std::map<int, float> scan(Air& air, ScanPlan plan, bool avoid_dc, int min_rate) {
    std::map<int, float> out;
    scan_channels(plan, avoid_dc, min_rate, air.capture(), [&](std::span<const ScanLevel> levels) {
        for (auto [hz, db] : levels) {
            require(!out.contains(hz), "channel measured twice");
            require(out.empty() || hz > out.rbegin()->first, "levels not ascending");
            out[hz] = db;
        }
        return true;
    }, {});
    require(out.size() == plan.channels.size(), "not every channel measured");
    return out;
}

float noise_ceiling(bool print) {
    // Pure noise across both broadcast rasters, several seeds and both
    // wideband and Kiwi-like windows: the largest level any empty channel reached.
    float worst = -99;
    std::vector<float> all;
    for (unsigned seed = 1; seed <= 6; ++seed)
        for (auto [rate, dc] : {std::pair{48000, 3.0}, {12000, 0.0}, {240000, 6.0}})
            for (const auto& [channels, step] : {std::pair{mw10(), 10000}, {sw49(), 5000}}) {
                Air air{.rate = rate, .dc = dc, .seed = seed};
                for (auto [hz, db] : scan(air, {channels, step}, dc > 0, rate)) {
                    worst = std::max(worst, db);
                    all.push_back(db);
                }
            }
    std::ranges::sort(all);
    if (print) std::cout << "noise levels: n=" << all.size() << " median " << all[all.size() / 2]
                         << " p99 " << all[all.size() * 99 / 100] << " max " << worst << " dB\n";
    return worst;
}

double amplitude(double cn0, int rate) { return std::sqrt(std::pow(10, cn0 / 10) / rate); }

void detection(bool print) {
    // Carrier amplitudes give carrier power over noise in a 1 Hz band:
    // C/N0 = 10 log10(A^2 * rate). Find the weakest reliably detected one.
    for (int rate : {12000, 48000}) {
        for (double cn0 : {26.0, 30.0, 40.0, 50.0, 60.0}) {
            const double a = amplitude(cn0, rate);
            float least = 99;
            for (unsigned seed = 1; seed <= 4; ++seed) {
                Air air{.stations = {{6000000, a}}, .rate = rate, .dc = rate > 12000 ? 3.0 : 0.0, .seed = seed};
                least = std::min(least, scan(air, {sw49(), 5000}, rate > 12000, rate).at(6000000));
            }
            if (print) std::cout << "rate " << rate << " C/N0 " << cn0 << " dB-Hz: lowest level " << least << " dB\n";
            require(cn0 < 30 || least >= scan_threshold_db, "missed a 30 dB-Hz or stronger carrier");
        }
    }
}

void band() {
    // A crowded MW band on a SpyServer-like 48 kS/s stream with a DC spike:
    // only real carriers are found, including a weak one beside a strong one
    // and both band edges; the strong station's neighbours stay quiet.
    const std::map<int, double> on_air{{530000, 50}, {1000000, 34}, {1200000, 75}, {1210000, 32}, {1710000, 45}};
    Air air{.rate = 48000, .dc = 8, .seed = 9};
    for (auto [hz, cn0] : on_air) air.stations.push_back({hz, amplitude(cn0, air.rate)});
    air.stations.push_back({1005000, amplitude(70, air.rate)}); // off the 10 kHz raster
    for (auto [hz, db] : scan(air, {mw10(), 10000}, true, 48000)) {
        const bool expected = on_air.contains(hz);
        require(expected == (db >= scan_threshold_db), "wrong decision at " + std::to_string(hz) + " Hz: " + std::to_string(db));
    }
    for (int center : air.centers)
        for (int hz : mw10()) require(std::abs(hz - center) >= 300, "channel placed on the DC spike");
    require(air.centers.size() < mw10().size() / 2, "wideband scan used one connection per channel");
}

void windows() {
    // Kiwi-like 12 kS/s: one connection per channel, centered on it.
    Air kiwi{.rate = 12000};
    const auto channels = sw49();
    scan(kiwi, {channels, 5000}, false, 12000);
    require(kiwi.centers == channels, "narrow windows are not one per channel");

    // The source grants less than requested: replan once, measure each channel once.
    Air narrow{.rate = 24000};
    scan(narrow, {mw10(), 10000}, true, 48000);
    Air exact{.rate = 24000};
    scan(exact, {mw10(), 10000}, true, 24000);
    require(narrow.centers.size() == exact.centers.size() + 1, "rate replan wasted more than one window");

    // An RTL-like 240 kS/s stream spans whole SW bands in one window.
    Air rtl{.rate = 240000, .dc = 30};
    for (auto [hz, db] : scan(rtl, {sw49(), 5000}, true, 240000))
        require(db < scan_threshold_db, "DC spike reported as a station");
    require(rtl.centers.size() <= 3, "240 kS/s windows too narrow");
}

void stops() {
    Air air;
    int windows = 0;
    scan_channels({mw10(), 10000}, true, 48000, air.capture(),
                  [&](std::span<const ScanLevel>) { return ++windows < 2; }, {});
    require(windows == 2 && air.centers.size() == 2, "sink false did not stop the scan");
    bool threw = false;
    try {
        scan_channels({mw10(), 10000}, true, 48000, [](int, int, IqSink) {}, [](auto) { return true; }, {});
    } catch (const std::runtime_error&) { threw = true; }
    require(threw, "an empty stream was accepted");
    std::stop_source stop;
    stop.request_stop();
    Air idle;
    scan_channels({mw10(), 10000}, true, 48000, idle.capture(), [](auto) { return true; }, stop.get_token());
    require(idle.centers.empty(), "stopped scan opened a stream");
}
}

// An RTL-SDR profile at the default 240 kS/s: a channel-power scan streams wide
// enough to share each connection among channels instead of one per station.
void rtl_width() {
    FakeRtlTcp rtl({{90000000, 0.5}});
    rtl.pace = 1024000;
    Receiver r;
    r.source = Source::RtlTcp;
    r.host = "127.0.0.1";
    r.port = rtl.port;
    r.rtl.rate = 240000;
    ScanPlan plan;
    for (int hz = 89000000; hz <= 91000000; hz += 100000) plan.channels.push_back(hz);
    plan.step = plan.bandwidth = 100000;
    plan.settle_ms = plan.measure_ms = 100;
    ScanLevel best{0, -100};
    size_t seen = 0;
    run_scan(r, plan, [&](std::span<const ScanLevel> levels) {
        for (const auto& level : levels) { ++seen; if (level.db > best.db) best = level; }
        return true;
    }, {});
    require(seen == plan.channels.size() && best.hz == 90000000, "wide RTL scan missed the station");
    require(rtl.last_rate == 1024000 && rtl.connections <= 4,
            "RTL scan used " + std::to_string(rtl.connections) + " connections at " + std::to_string(rtl.last_rate) + " S/s");
}

int main(int argc, char** argv) try {
    const bool print = argc > 1 && std::string(argv[1]) == "--stats";
    // Gaussian noise across 3240 channels stays below 3 dB; keep 3 dB margin.
    require(noise_ceiling(print) <= scan_threshold_db - 3, "noise reached the detection threshold");
    detection(print);
    band();
    windows();
    stops();
    rtl_width();
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
