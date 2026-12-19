#include "core/hf/hf.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace {
using namespace zdx;
using namespace zdx::hf;
constexpr int window = 10 * sample_rate;
constexpr int band20 = 14'100'000;
constexpr int band17 = 18'110'000;
constexpr int64_t midnight = std::chrono::duration_cast<std::chrono::seconds>(
    std::chrono::sys_days(std::chrono::year(2026) / 1 / 1).time_since_epoch()).count() * sample_rate;

void require(bool ok, const char* failure) {
    if (!ok) throw std::runtime_error(failure);
}

constexpr std::string_view un = "....- ..- .---- ..- -."; // 4U1UN
constexpr std::string_view ca = "...- . ---.. .- -";      // VE8AT
constexpr std::string_view ve = "-.-- ...- ..... -...";    // YV5B

struct Signal {
    std::string_view id = un;
    double tone = 700, offset = 0, drift = 0;
    double amplitude = 9000, noise = 1100, interferer = 0;
    double cadence = 1.162;
    bool carrier = false, stepped = true, tail_carrier = false;
    int heard = 4;
    uint32_t seed = 0x64ab23bc;
};

// Timing from the NCDXF controller description, synthesized here as keyed CW
// independent of the detector: 54 ms dit, 20 ms key-up latency, 7 dits after ID.
std::vector<int16_t> waveform(Signal signal = {}) {
    std::vector<double> envelope(window);
    auto key = [&](double from, double duration, double level) {
        const int first = static_cast<int>(std::lround(from * sample_rate));
        const int last = std::min(window, static_cast<int>(std::lround((from + duration) * sample_rate)));
        std::fill(envelope.begin() + first, envelope.begin() + last, level);
    };
    if (signal.carrier) key(0, 10, 1);
    else {
        double onset = 0.020;
        for (char element : signal.id) {
            if (element == ' ') onset += 0.108; // one dit already follows every element
            else {
                const double length = element == '-' ? 0.162 : 0.054;
                key(onset, length, 1);
                onset += length + 0.054;
            }
        }
        onset += 0.324;
        for (int i = 0; i < signal.heard; ++i) {
            const double level = signal.stepped ? std::pow(10.0, -0.5 * i) : 1;
            key(onset + i * signal.cadence, 1, level);
        }
        if (signal.tail_carrier) key(onset + 2 * signal.cadence, 4, 0.1);
    }
    std::vector<int16_t> pcm(window);
    for (int i = 0; i < window; ++i) {
        const double t = double(i) / sample_rate;
        const double cycles = (signal.tone + signal.offset - 5 * signal.drift) * t +
                              0.5 * signal.drift * t * t;
        signal.seed = 1664525u * signal.seed + 1013904223u;
        const double noise = signal.noise * (double(signal.seed >> 8) / 8388608.0 - 1);
        const double sample = signal.amplitude * envelope[i] * std::cos(2 * std::numbers::pi * cycles + 0.3) +
                              signal.interferer * std::cos(2 * std::numbers::pi * (signal.tone + 120) * t) + noise;
        pcm[i] = static_cast<int16_t>(std::lround(sample));
    }
    return pcm;
}

struct Capture {
    using Row = std::pair<int64_t, std::string>;
    std::vector<Row> rows;
    std::vector<std::string> statuses;
    std::unique_ptr<Decoder> decoder;

    explicit Capture(Config config = {Kind::Beacon, 0, false, band20 - 700, true})
        : decoder(beacon(config, {.text = [this](auto tick, auto line) { rows.emplace_back(tick, line); },
                                  .status = [this](auto line) { statuses.emplace_back(line); }})) {}

    void feed(int64_t tick, std::span<const int16_t> pcm) {
        // Asynchronous chunk boundaries do not line up with analysis blocks or UTC.
        constexpr int chunks[] {1, 149, 602, 8191, 7, 991};
        size_t i = 0;
        while (!pcm.empty()) {
            const auto count = std::min(pcm.size(), static_cast<size_t>(chunks[i++ % std::size(chunks)]));
            decoder->push(tick, pcm.first(count));
            pcm = pcm.subspan(count);
            tick += static_cast<int64_t>(count);
        }
    }
};

void expected(const Capture::Row& row, int64_t tick, std::string_view call) {
    require(row.first == tick, "measurement not timestamped at UTC window start");
    require(row.second.starts_with("Beacon-like CW") &&
            row.second.find("expected " + std::string(call) + " (schedule only)") != std::string::npos,
            "scheduled station was absent or presented as a measured ID");
}

void frequency(const Capture::Row& row, double offset, double drift) {
    const auto pos = row.second.find("offset ");
    double measured_offset = 0, measured_drift = 0;
    require(pos != std::string::npos &&
            std::sscanf(row.second.c_str() + pos, "offset %lf Hz, drift %lf Hz/s", &measured_offset, &measured_drift) == 2,
            "measurement lacked frequency tracking");
    require(std::abs(measured_offset - offset) < 1.0 && std::abs(measured_drift - drift) < 0.8,
            "incorrect tone offset or drift estimate");
}

void power_steps(const Capture::Row& row) {
    const auto pos = row.second.find(": ");
    double snr[4];
    require(pos != std::string::npos &&
            std::sscanf(row.second.c_str() + pos + 2, "%lf dB / %lf dB / %lf dB / %lf dB", snr, snr + 1, snr + 2, snr + 3) == 4,
            "strong waveform lost a power step");
    for (int i = 1; i < 4; ++i)
        require(std::abs((snr[i - 1] - snr[i]) - 10.0) < 2.5, "wrong relative dash power");
}

void utc_windows() {
    Capture capture;
    auto previous = waveform({.id = ve, .offset = -27.3});
    auto current = waveform({.offset = 37.6});
    auto next = waveform({.id = ca, .offset = -52.1});
    capture.feed(midnight - window, previous);
    capture.feed(midnight, std::span(current).first(window - 1));
    require(capture.rows.size() == 1, "measurement escaped before the complete UTC window");
    capture.feed(midnight + window - 1, std::span(current).last(1));
    capture.feed(midnight + window, next);
    capture.decoder->finish();
    require(capture.rows.size() == 3 && capture.statuses.empty(), "adjacent UTC windows were lost");
    expected(capture.rows[0], midnight - window, "YV5B");
    expected(capture.rows[1], midnight, "4U1UN");
    expected(capture.rows[2], midnight + window, "VE8AT");
    frequency(capture.rows[0], -27.3, 0);
    frequency(capture.rows[1], 37.6, 0);
    frequency(capture.rows[2], -52.1, 0);
    power_steps(capture.rows[1]);

    Capture repeat;
    repeat.decoder->push(midnight, current);
    repeat.decoder->push(midnight + 18 * window, current);
    repeat.decoder->finish();
    require(repeat.rows.size() == 2 && repeat.rows[0] == capture.rows[1] &&
            repeat.rows[1].second == repeat.rows[0].second, "not stable across chunking or a schedule cycle");
    expected(repeat.rows[1], midnight + 18 * window, "4U1UN");

    Capture other_band({Kind::Beacon, 1135, false, band17 - 1135, true});
    other_band.feed(midnight + window, waveform({.id = ca, .tone = 1135, .offset = -25.7}));
    other_band.decoder->finish();
    require(other_band.rows.size() == 1 && other_band.rows[0].second.find("18110000 Hz") != std::string::npos,
            "non-default USB tone or band not measured");
    // Deliberately transmit a different ID to ensure the displayed station is schedule-only.
    expected(other_band.rows[0], midnight + window, "4U1UN");
    frequency(other_band.rows[0], -25.7, 0);

    Capture before_epoch;
    before_epoch.feed(-window - 17, std::span(previous).last(17));
    before_epoch.feed(-window, previous);
    before_epoch.decoder->finish();
    require(before_epoch.rows.size() == 1, "fractional pre-epoch tick misaligned a UTC window");
    expected(before_epoch.rows[0], -window, "YV5B");
}

void interruption() {
    auto pcm = waveform();
    std::span<const int16_t> all(pcm);
    Capture capture;
    capture.feed(midnight + 17, all.subspan(17));
    capture.feed(midnight + window, all.first(4701));
    capture.feed(midnight + window + 4702, all.subspan(4702)); // lose one sample, even before the dashes
    require(capture.rows.empty(), "initial fragment or gapped window was measured");
    capture.feed(midnight + 2 * window, all);
    capture.feed(midnight + 3 * window, all.first(window - 1));
    capture.decoder->finish();
    capture.decoder->finish();
    require(capture.rows.size() == 1 && capture.statuses.empty(), "gap did not recover or EOF flushed a partial window");
    expected(capture.rows[0], midnight + 2 * window, "W6WX");

    Capture incomplete;
    incomplete.feed(midnight + 1, all.subspan(1));
    incomplete.decoder->finish();
    require(incomplete.rows.empty() && incomplete.statuses.size() == 1 &&
            incomplete.statuses[0].find("no complete 10 s UTC capture") != std::string::npos,
            "missing window did not report no-capture status");
}

void calibrated_only() {
    const auto pcm = waveform();
    for (const Config config : {Config{Kind::Beacon, 0, false, band20 - 700, false},
                                Config{Kind::Beacon, 0, false, band20 - 699, true},
                                Config{Kind::Beacon, 0, false, band20, true}}) {
        Capture capture(config);
        capture.feed(midnight, pcm);
        capture.decoder->finish();
        require(capture.rows.empty() && capture.statuses.size() == 1 &&
                capture.statuses[0].find("uncalibrated") != std::string::npos,
                "unknown UTC or inexact RF yielded a station measurement");
    }
}

void detection() {
    Capture weak;
    weak.feed(midnight, waveform({.offset = 18.5, .drift = -3.1, .amplitude = 2600,
                                  .noise = 3800, .interferer = 4200, .heard = 2}));
    weak.decoder->finish();
    require(weak.rows.size() == 1, "drifting noisy beacon lost despite two visible dashes");
    frequency(weak.rows[0], 18.5, -3.1);
    require(weak.rows[0].second.ends_with("not seen / not seen"), "unheard lower-power dashes reported as measured");

    Capture rising;
    rising.feed(midnight, waveform({.offset = -36.4, .drift = 4.2, .noise = 3500}));
    rising.decoder->finish();
    require(rising.rows.size() == 1, "positive drift across audio bins lost");
    frequency(rising.rows[0], -36.4, 4.2);

    Capture tail;
    tail.feed(midnight, waveform({.offset = -14.1, .tail_carrier = true, .heard = 2}));
    tail.decoder->finish();
    require(tail.rows.size() == 1 && tail.rows[0].second.ends_with("not seen / not seen"),
            "persistent interference was counted as a weaker beacon dash");

    const std::pair<Signal, const char*> negatives[] = {
        {{.amplitude = 0, .noise = 7000}, "noise"},
        {{.amplitude = 0, .noise = 0}, "silence"},
        {{.offset = 13, .carrier = true}, "steady carrier"},
        {{.offset = -19, .stepped = false}, "equal-power dashes"},
        {{.offset = -7, .heard = 1}, "one dash"},
        {{.offset = 22, .cadence = 1.34}, "mistimed steps"},
        {{.offset = 77.5}, "off-frequency steps"},
    };
    for (const auto& [signal, description] : negatives) {
        Capture rejected;
        rejected.feed(midnight, waveform(signal));
        rejected.decoder->finish();
        if (!rejected.rows.empty())
            throw std::runtime_error(std::string(description) + " yielded " + rejected.rows[0].second);
        require(rejected.statuses.size() == 1 &&
                rejected.statuses[0].find("no qualifying stepped CW") != std::string::npos,
                "complete rejected slot did not report no detection");
    }
}
} // namespace

int main() {
    utc_windows();
    interruption();
    calibrated_only();
    detection();
}
