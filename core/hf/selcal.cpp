#include "hf.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <utility>

namespace zdx::hf {
namespace {
// ICAO Annex 10, Vol. III, Part II, Ch. 3: the original 16 red tones.
constexpr std::string_view letters = "ABCDEFGHJKLMPQRS";
constexpr std::array<double, letters.size()> frequencies{
    312.6, 346.7, 384.6, 426.6, 473.2, 524.8, 582.1, 645.7,
    716.1, 794.3, 881.0, 977.2, 1083.9, 1202.3, 1333.5, 1479.1
};
constexpr int hop = sample_rate / 100; // 10 ms
constexpr int halfWindow = 3, windowBlocks = 2 * halfWindow + 1;
constexpr int windowSize = windowBlocks * hop;
constexpr int16_t pcmFloor = 16; // RMS counts; ignore digital silence/roundoff
constexpr int pulseMin = 75, pulseMax = 125, gapMin = 10, gapMax = 30;
constexpr int timingSlop = 1; // uncertainty of a blockwise edge estimate
constexpr int duplicateWindow = 1000; // 10 s, measured from last emitted call
using Mask = uint16_t;

struct Bin {
    float re = 0, im = 0;
    float power() const { return re * re + im * im; }
};
struct Filter {
    float cos, sin, hopCos, hopSin, tolerance;
};
struct Analysis {
    std::array<float, windowSize> weight{};
    std::array<Filter, frequencies.size()> filters{};
    double weightSum = 0;

    Analysis() {
        constexpr double tau = 2 * std::numbers::pi;
        for (int i = 0; i < windowSize; ++i) {
            weight[i] = float(0.5 - 0.5 * std::cos(tau * i / (windowSize - 1)));
            weightSum += weight[i];
        }
        for (size_t i = 0; i < frequencies.size(); ++i) {
            double w = tau * frequencies[i] / sample_rate;
            // Allow residual HF receive mistuning in addition to the ICAO ±0.15% transmit limit.
            filters[i] = {float(std::cos(w)), float(std::sin(w)), float(std::cos(w * hop)),
                          float(std::sin(w * hop)), float(5 + 0.0015 * frequencies[i])};
        }
    }
};

struct Chord {
    Mask mask = 0;
    float power = 0;
};
struct Pulse {
    Mask mask;
    int64_t begin, end;
    float power;
};
struct Run {
    Mask mask;
    int64_t begin;
    float powerSum;
    int count;
};

class Selcal final : public Decoder {
public:
    explicit Selcal(Sink sink) : sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (pcm.empty()) return;
        if (nextTick_ && *nextTick_ != tick) finish();
        if (!nextTick_) startTick_ = tick;
        nextTick_ = tick + int64_t(pcm.size());
        while (!pcm.empty()) {
            auto& block = samples_[blocks_ % windowBlocks];
            size_t n = std::min(pcm.size(), block.size() - filled_);
            std::copy_n(pcm.begin(), n, block.begin() + filled_);
            pcm = pcm.subspan(n);
            filled_ += n;
            if (filled_ != block.size()) continue;
            float sum = 0, squares = 0;
            for (float x : block) {
                sum += x;
                squares += x * x;
            }
            blockPower_[blocks_ % blockPower_.size()] = (squares - sum * sum / hop) / hop;
            ++blocks_;
            filled_ = 0;
            if (blocks_ > halfWindow) advance(blocks_ - halfWindow - 1, detect());
        }
    }

    void finish() override {
        // A pulse still present at the capture boundary has no observed end.
        if (run_ || first_) status("SELCAL: incomplete pulse sequence");
        run_.reset();
        first_.reset();
        nextTick_.reset();
        blocks_ = 0;
        filled_ = 0;
        samples_ = {};
        bins_ = {};
        recent_ = {};
        recentIndex_ = 0;
    }

private:
    Chord detect() {
        static const Analysis analysis;
        std::array<float, windowSize> weighted;
        double sum = 0, squares = 0;
        for (int j = 0, index = int(blocks_ % windowBlocks); j < windowBlocks; ++j) {
            const auto& block = samples_[index];
            for (int i = 0; i < hop; ++i) {
                int k = j * hop + i;
                float x = block[i];
                weighted[k] = analysis.weight[k] * x;
                sum += weighted[k];
                squares += weighted[k] * x;
            }
            if (++index == windowBlocks) index = 0;
        }
        const double mean = sum / analysis.weightSum;
        const double power = squares / analysis.weightSum - mean * mean;
        const auto& previous = bins_[binSet_];
        binSet_ = !binSet_;
        auto& bins = bins_[binSet_];
        if (power < pcmFloor * pcmFloor) {
            bins = {};
            return {};
        }

        size_t strongest = 0, runnerUp = 0;
        float a = -1, b = -1, c = -1;
        for (size_t i = 0; i < bins.size(); ++i) {
            const Filter& f = analysis.filters[i];
            float s1 = 0, s2 = 0, coeff = 2 * f.cos;
            for (float v : weighted) {
                float s0 = v + coeff * s1 - s2;
                s2 = s1;
                s1 = s0;
            }
            bins[i] = {s1 - f.cos * s2, f.sin * s2};
            const float p = bins[i].power();
            if (p > a) {
                c = b;
                b = a;
                a = p;
                runnerUp = strongest;
                strongest = i;
            } else if (p > b) {
                c = b;
                b = p;
                runnerUp = i;
            } else if (p > c) {
                c = p;
            }
        }
        if (b < a * 0.18f || c > b * 0.12f) return {};

        // Measure frequency from the phase advance of overlapping windows. This
        // separates a mistuned/off-table tone from one merely near a strong bin.
        std::array<double, 2> energy;
        Mask mask = 0;
        int n = 0;
        for (size_t i : {strongest, runnerUp}) {
            const auto [r, u] = previous[i];
            const auto [s, v] = bins[i];
            const float level = bins[i].power();
            if (previous[i].power() < level * 0.3f) return {};
            const auto& f = analysis.filters[i];
            float re = r * s + u * v, im = r * v - u * s;
            double delta = std::atan2(im * f.hopCos - re * f.hopSin,
                                      re * f.hopCos + im * f.hopSin) * 100 / (2 * std::numbers::pi);
            if (std::abs(delta) > f.tolerance) return {};
            // Compensate Hann amplitude loss away from the bin center (|x| < 0.51).
            double x = delta * (double(windowSize) / sample_rate), xx = x * x;
            double gain = 1 - xx * (0.645 - 0.17 * xx);
            energy[n++] = level / (gain * gain);
            mask |= Mask(1u << i);
        }
        // The transmitted tones are within 3 dB; allow another 3 dB of receiver imbalance.
        if (std::min(energy[0], energy[1]) < 0.25 * std::max(energy[0], energy[1])) return {};
        double combined = (energy[0] + energy[1]) * 2 / (analysis.weightSum * analysis.weightSum);
        // Reject additional non-SELCAL tones and broadband energy, not just a third table tone.
        if (combined < 0.76 * power) return {};
        return {mask, float(combined)};
    }

    float powerAt(int64_t block) const {
        return block < 0 ? 0.f : blockPower_[block % blockPower_.size()];
    }

    void advance(int64_t center, Chord chord) {
        if (run_ && run_->mask == chord.mask) {
            // Cap the accumulator once the run is unambiguously too long.
            if (run_->count <= pulseMax + 4) {
                run_->powerSum += chord.power;
                ++run_->count;
            }
            return;
        }
        if (run_) endRun(center);
        if (chord.mask) {
            int64_t begin = center;
            // The spectral window erodes the chord edges; recover them using
            // short-block energy, whose time resolution is the analysis hop.
            while (begin > 0 && begin > center - 2 && powerAt(begin - 1) >= chord.power * 0.5f) --begin;
            if (first_ && !validGap(*first_, begin, chord.power)) {
                status("SELCAL: invalid inter-pulse gap");
                first_.reset();
            }
            run_ = Run{chord.mask, begin, chord.power, 1};
        } else if (first_ && center > first_->end + gapMax + 3) {
            status("SELCAL: missing second pulse");
            first_.reset();
        }
    }

    bool validGap(const Pulse& first, int64_t begin, float power) const {
        int64_t gap = begin - first.end;
        if (gap < gapMin - timingSlop || gap > gapMax + timingSlop) return false;
        const float limit = 0.32f * std::min(first.power, power);
        for (int64_t i = first.end + 2; i < begin - 2; ++i) {
            if (powerAt(i) >= limit) return false;
        }
        return true;
    }

    void endRun(int64_t center) {
        const Run run = *run_;
        run_.reset();
        const float power = run.powerSum / run.count;
        int64_t end = center - 1;
        while (end <= center + 2 && powerAt(end) >= power * 0.5f) ++end;
        if (end > center + 2) end = center;
        const int64_t length = end - run.begin;
        if (length < pulseMin - timingSlop || length > pulseMax + timingSlop) {
            if (first_ || length >= gapMin) status("SELCAL: invalid pulse duration");
            first_.reset();
            return;
        }
        if (!first_) {
            first_ = Pulse{run.mask, run.begin, end, power};
            return;
        }
        const Pulse first = *first_;
        first_.reset();
        if (first.mask & run.mask) {
            status("SELCAL: repeated tone in code");
            return;
        }

        // Tones within a pulse are simultaneous and have no wire order. Name
        // them in ascending letter order without changing the pulse order.
        const auto key = (uint32_t(first.mask) << 16) | run.mask;
        for (const auto& recent : recent_) {
            if (recent.key == key && first.begin - recent.begin <= duplicateWindow) return;
        }
        recent_[recentIndex_] = {key, first.begin};
        recentIndex_ = (recentIndex_ + 1) % recent_.size();
        if (!sink_.report) return;
        auto letter = [](Mask mask) { return letters[std::countr_zero(mask)]; };
        sink_.report({startTick_ + first.begin * hop, "SELCAL",
                      std::string{letter(first.mask), letter(Mask(first.mask & (first.mask - 1))), '-',
                                  letter(run.mask), letter(Mask(run.mask & (run.mask - 1)))},
                      std::nullopt});
    }

    void status(std::string_view text) const {
        if (sink_.status) sink_.status(text);
    }

    Sink sink_;
    std::array<std::array<int16_t, hop>, windowBlocks> samples_{};
    std::array<std::array<Bin, frequencies.size()>, 2> bins_{};
    bool binSet_ = false;
    // Only gap validation needs older energy blocks; the maximum gap is 300 ms.
    std::array<float, 64> blockPower_{};
    std::optional<int64_t> nextTick_;
    int64_t startTick_ = 0, blocks_ = 0;
    size_t filled_ = 0;
    std::optional<Pulse> first_;
    std::optional<Run> run_;
    struct Recent { uint32_t key = 0; int64_t begin = 0; };
    // At least 1.57 s per non-overlapping call, so eight entries cover 10 s.
    std::array<Recent, 8> recent_{};
    size_t recentIndex_ = 0;
};
} // namespace

std::unique_ptr<Decoder> selcal(Config, Sink sink) {
    return std::make_unique<Selcal>(std::move(sink));
}
} // namespace zdx::hf
