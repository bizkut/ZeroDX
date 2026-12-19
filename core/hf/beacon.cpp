#include "core/hf/hf.hpp"
#include "core/schedule.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iterator>
#include <locale>
#include <numbers>
#include <sstream>
#include <utility>

namespace zdx::hf {
namespace {
constexpr int slot_seconds = 10;
constexpr int slot_samples = slot_seconds * sample_rate;
constexpr int hop_ms = 50;
constexpr int hop = sample_rate * hop_ms / 1000;
constexpr int frames = slot_samples / hop - 1;
constexpr int bin_hz = 10;
constexpr int center = 16;
constexpr int bins = 2 * center + 1;
constexpr int search_bins = 6;
// NCDXF controller timing: a variable-length 22 WPM ID, then one-second dashes
// separated by three 54 ms Morse elements. We do not decode or match the ID.
// https://www.ncdxf.org/beacon/beaconcontroller.html
constexpr int dash_ms = 1000;
constexpr int gap_ms = 162;
constexpr int cadence_ms = dash_ms + gap_ms;
constexpr std::array beacon_rf{14'100'000, 18'110'000, 21'150'000, 24'930'000, 28'200'000};
constexpr std::string_view service = "NCDXF beacon";
using Spectrum = std::array<double, bins>;

const Schedule& schedule() {
    static const Schedule value{std::filesystem::path{}};
    return value;
}

struct Powers {
    double on, noise, early, late;
    double excess() const { return on - noise; }
    bool sustained(double snr) const {
        return excess() > snr * noise && std::min(early, late) > noise + 0.35 * excess();
    }
};

struct DashStart { int ms, bin; };
struct Track {
    double offset, drift; // Hz at the slot midpoint, Hz/s
    double bin(double seconds) const {
        return center + (offset + drift * (seconds - slot_seconds / 2.0)) / bin_hz;
    }
};

constexpr int frame_at_or_after(int ms) { return (ms + hop_ms - 1) / hop_ms - 1; }
constexpr double frame_seconds(int frame) { return (frame + 1) * hop_ms / 1000.0; }

// Eight equally narrow channels 50–80 Hz on either side of the measurement.
// Their median is less sensitive to a neighboring carrier than their mean.
template<class Power>
double nearby(int bin, Power power) {
    std::array<double, 8> flank;
    for (int i = 0; i < 4; ++i) {
        flank[i] = power(bin - 5 - i);
        flank[4 + i] = power(bin + 5 + i);
    }
    std::ranges::sort(flank);
    return std::max(1.0, (flank[3] + flank[4]) / 2);
}

class Beacon final : public Decoder {
public:
    Beacon(Config config, Sink sink) : sink_(std::move(sink)) {
        const int tone = config.tone ? config.tone : 700;
        const auto rf = int64_t(config.dial) + tone;
        if (!config.timed) {
            disable("Beacon uncalibrated: a UTC reference is required");
        } else if (tone <= center * bin_hz || tone >= sample_rate / 2 - center * bin_hz) {
            disable("Beacon uncalibrated: CW tone leaves no room for nearby noise measurement");
        } else if (std::ranges::find(beacon_rf, rf) == beacon_rf.end()) {
            disable("Beacon uncalibrated: set the USB dial so dial + tone equals the beacon RF");
        } else {
            rf_ = static_cast<int>(rf);
            sums_[0] = {};
            constexpr double radians = 2 * std::numbers::pi / sample_rate;
            for (int b = 0; b < bins; ++b)
                coefficients_[b] = 2 * std::cos(radians * (tone + (b - center) * bin_hz));
            for (int i = 0; i < 2 * hop; ++i)
                hann_[i] = 0.5 - 0.5 * std::cos(std::numbers::pi * i / hop);
        }
    }

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (finished_ || disabled_ || pcm.empty()) return;
        if (filled_ && tick != start_ + filled_) filled_ = 0;
        while (!pcm.empty()) {
            if (!filled_) {
                auto phase = tick % slot_samples;
                if (phase < 0) phase += slot_samples;
                if (phase) {
                    const auto skip = std::min(pcm.size(), static_cast<size_t>(slot_samples - phase));
                    pcm = pcm.subspan(skip);
                    tick += static_cast<int64_t>(skip);
                    continue;
                }
                start_ = tick;
                const auto matches = schedule().likely(rf_, start_ / sample_rate);
                auto match = std::ranges::find(matches, service, &ScheduleMatch::service);
                if (match == matches.end() || std::ranges::find(std::next(match), matches.end(),
                                                               service, &ScheduleMatch::service) != matches.end()) {
                    disable("Beacon uncalibrated: no unambiguous NCDXF schedule entry");
                    return;
                }
                expected_ = match->station;
            }
            const int block = filled_ / hop;
            const int used = filled_ % hop;
            const auto count = std::min(pcm.size(), static_cast<size_t>(hop - used));
            std::ranges::copy(pcm.first(count), audio_[block % 2].begin() + used);
            pcm = pcm.subspan(count);
            tick += static_cast<int64_t>(count);
            filled_ += static_cast<int>(count);
            if (used + static_cast<int>(count) == hop && block) spectrum(block);
            if (filled_ == slot_samples) {
                captured_ = true;
                filled_ = 0;
                measure();
            }
        }
    }

    void finish() override {
        if (finished_) return;
        finished_ = true;
        if (disabled_ || !sink_.status) return;
        if (!captured_) sink_.status("Beacon: no complete 10 s UTC capture");
        else if (!detected_) sink_.status("Beacon: no qualifying stepped CW detected");
    }

private:
    void disable(std::string_view reason) {
        disabled_ = true;
        if (sink_.status) sink_.status(reason);
    }

    void spectrum(int block) {
        std::array<double, 2 * hop> weighted;
        for (int i = 0; i < hop; ++i) {
            weighted[i] = audio_[(block - 1) % 2][i] * hann_[i];
            weighted[hop + i] = audio_[block % 2][i] * hann_[hop + i];
        }
        for (int b = 0; b < bins; ++b) {
            double prev = 0, older = 0;
            for (double sample : weighted) {
                const double current = sample + coefficients_[b] * prev - older;
                older = prev;
                prev = current;
            }
            const double power = prev * prev + older * older - coefficients_[b] * prev * older;
            sums_[block][b] = sums_[block - 1][b] + std::max(0.0, power);
        }
    }

    double frame_power(int i, int b) const { return sums_[i + 1][b] - sums_[i][b]; }

    double average(int b, int begin, int end) const {
        const auto x = frame_at_or_after(begin), y = frame_at_or_after(end);
        return (sums_[y][b] - sums_[x][b]) / (y - x);
    }

    Powers coarse_dash(int b, int start) const {
        const auto on = [this, start](int bin) { return average(bin, start + 100, start + 900); };
        return {on(b), nearby(b, on), average(b, start + 100, start + 300),
                average(b, start + 700, start + 900)};
    }

    DashStart find_dashes() const {
        double best = 0;
        DashStart result{};
        // All nominal IDs leave the first dash within this span; the range also
        // allows modest clock/keying latency without using the expected call as evidence.
        for (int b = center - search_bins; b <= center + search_bins; ++b) {
            for (int ms = 2000; ms <= 5000; ms += hop_ms) {
                const auto first = coarse_dash(b, ms);
                if (!first.sustained(9)) continue;
                const auto second = coarse_dash(b, ms + cadence_ms);
                if (!second.sustained(3)) continue;
                const double ratio = first.excess() / second.excess();
                if (ratio < 2.5 || ratio > 40) continue;
                const double before = average(b, ms - 75, ms - 25);
                const int gap_center = ms + dash_ms + gap_ms / 2;
                const double gap = average(b, gap_center - 25, gap_center + 25);
                const double next_gap = average(b, gap_center + cadence_ms - 25, gap_center + cadence_ms + 25);
                if (before > 3 * first.noise + 0.12 * first.excess() ||
                    std::max(gap, next_gap) > 3 * second.noise + 0.25 * second.excess()) continue;
                const double score = second.excess() / (second.noise + gap + next_gap) *
                                     first.excess() / (first.noise + before);
                if (score > best) {
                    best = score;
                    result = {ms, b};
                }
            }
        }
        return result;
    }

    bool track_frequency(DashStart start, Track& track) const {
        double weight = 0, t = 0, tt = 0, f = 0, ff = 0, tf = 0;
        for (int dash = 0; dash < 2; ++dash) {
            const int ms = start.ms + dash * cadence_ms;
            const double noise = coarse_dash(start.bin, ms).noise;
            int used = 0;
            for (int i = frame_at_or_after(ms + 150); i < frame_at_or_after(ms + 850); ++i) {
                int b = start.bin - 2;
                double peak = frame_power(i, b);
                for (int j = b + 1; j <= start.bin + 2; ++j) {
                    const double p = frame_power(i, j);
                    if (p > peak) {
                        b = j;
                        peak = p;
                    }
                }
                if (peak < 4 * noise) continue;
                // Frequency interpolation on the log-power Hann main lobe.
                const double left = std::log(std::max(1.0, frame_power(i, b - 1)));
                const double mid = std::log(peak);
                const double right = std::log(std::max(1.0, frame_power(i, b + 1)));
                if (mid <= left || mid <= right) continue;
                const double hz = bin_hz * (b - center + (right - left) / (2 * (2 * mid - left - right)));
                const double time = frame_seconds(i) - slot_seconds / 2.0;
                const double w = std::min(12.0, peak / noise);
                ++used;
                weight += w;
                t += w * time;
                tt += w * time * time;
                f += w * hz;
                ff += w * hz * hz;
                tf += w * time * hz;
            }
            if (used < 6) return false;
        }
        const double variance = tt - t * t / weight;
        const double covariance = tf - t * f / weight;
        track.drift = covariance / variance;
        track.offset = (f - track.drift * t) / weight;
        const double residual = (ff - f * f / weight - track.drift * covariance) / weight;
        return std::abs(track.offset) <= search_bins * bin_hz &&
               std::abs(track.drift) <= 5 && residual <= 9;
    }

    static int tracked_bin(Track track, int frame) {
        return std::clamp(static_cast<int>(std::lround(track.bin(frame_seconds(frame)))), 8, bins - 9);
    }

    Powers tracked_dash(Track track, int start) const {
        Spectrum sum{};
        double early = 0, late = 0;
        int n_early = 0, n_late = 0;
        const int first = frame_at_or_after(start + 100), last = frame_at_or_after(start + 900);
        for (int i = first; i < last; ++i) {
            const int b = tracked_bin(track, i);
            const double on = frame_power(i, b);
            sum[center] += on;
            for (int j = 5; j <= 8; ++j) {
                sum[center - j] += frame_power(i, b - j);
                sum[center + j] += frame_power(i, b + j);
            }
            if ((i + 1) * hop_ms < start + 300) {
                early += on;
                ++n_early;
            } else if ((i + 1) * hop_ms >= start + 700) {
                late += on;
                ++n_late;
            }
        }
        const auto on = [&sum, n = last - first](int b) { return sum[b] / n; };
        return {on(center), nearby(center, on), early / n_early, late / n_late};
    }

    void measure() {
        const auto start = find_dashes();
        Track track;
        if (!start.ms || !track_frequency(start, track)) return;
        std::array<Powers, 4> dashes;
        for (int i = 0; i < 4; ++i) dashes[i] = tracked_dash(track, start.ms + i * cadence_ms);
        if (!dashes[0].sustained(9) || !dashes[1].sustained(3)) return;
        const double ratio = dashes[0].excess() / dashes[1].excess();
        if (ratio < 2.5 || ratio > 40) return;
        detected_ = true;
        if (!sink_.text) return;
        std::ostringstream line;
        line.imbue(std::locale::classic());
        const auto rounded = [](double x) { return std::abs(x) < 0.05 ? 0.0 : x; };
        line << "Beacon-like CW at " << rf_ << " Hz; expected " << expected_ << " (schedule only); "
             << std::fixed << std::setprecision(1) << std::showpos << "offset " << rounded(track.offset)
             << " Hz, drift " << rounded(track.drift) << " Hz/s; dash SNR (~15 Hz, nominal 100/10/1/0.1 W): ";
        double last_excess = dashes[1].excess();
        for (int i = 0; i < static_cast<int>(dashes.size()); ++i) {
            if (i) line << " / ";
            const auto& dash = dashes[i];
            if (i >= 2) {
                const int off = frame_at_or_after(start.ms + i * cadence_ms + dash_ms + gap_ms / 2 - 25);
                if (!dash.sustained(3) || dash.excess() >= 0.6 * last_excess ||
                    frame_power(off, tracked_bin(track, off)) > 3 * dash.noise + 0.25 * dash.excess()) {
                    line << "not seen";
                    continue;
                }
                last_excess = dash.excess();
            }
            line << 10 * std::log10(dash.excess() / dash.noise) << " dB";
        }
        sink_.text(start_, line.str());
    }

    Sink sink_;
    int rf_ = 0;
    bool disabled_ = false, finished_ = false, captured_ = false, detected_ = false;
    int filled_ = 0;
    int64_t start_ = 0;
    std::string expected_;
    Spectrum coefficients_;
    std::array<double, 2 * hop> hann_;
    std::array<std::array<int16_t, hop>, 2> audio_;
    std::array<Spectrum, frames + 1> sums_;
};
} // namespace

std::unique_ptr<Decoder> beacon(Config config, Sink sink) {
    return std::make_unique<Beacon>(config, std::move(sink));
}
} // namespace zdx::hf
