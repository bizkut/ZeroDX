#include "core/hf/hf.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <utility>

namespace zdx::hf {
namespace {
// G3PLX PSK31 Varicode assignments in ASCII order (arrl.org/psk31-spec).
// No code starts or ends with zero or contains the character separator 00.
constexpr auto varicode = [] {
    constexpr std::array codes{
        0x2ab, 0x2db, 0x2ed, 0x377, 0x2eb, 0x35f, 0x2ef, 0x2fd,
        0x2ff, 0x0ef, 0x01d, 0x36f, 0x2dd, 0x01f, 0x375, 0x3ab,
        0x2f7, 0x2f5, 0x3ad, 0x3af, 0x35b, 0x36b, 0x36d, 0x357,
        0x37b, 0x37d, 0x3d7, 0x355, 0x35d, 0x3bb, 0x2fb, 0x37f,
        0x001, 0x1ff, 0x15f, 0x1f5, 0x1db, 0x2d5, 0x2bb, 0x17f,
        0x0fb, 0x0f7, 0x16f, 0x1df, 0x075, 0x035, 0x057, 0x1af,
        0x0b7, 0x0bd, 0x0ed, 0x0ff, 0x177, 0x15b, 0x16b, 0x1ad,
        0x1ab, 0x1b7, 0x0f5, 0x1bd, 0x1ed, 0x055, 0x1d7, 0x2af,
        0x2bd, 0x07d, 0x0eb, 0x0ad, 0x0b5, 0x077, 0x0db, 0x0fd,
        0x155, 0x07f, 0x1fd, 0x17d, 0x0d7, 0x0bb, 0x0dd, 0x0ab,
        0x0d5, 0x1dd, 0x0af, 0x06f, 0x06d, 0x157, 0x1b5, 0x15d,
        0x175, 0x17b, 0x2ad, 0x1f7, 0x1ef, 0x1fb, 0x2bf, 0x16d,
        0x2df, 0x00b, 0x05f, 0x02f, 0x02d, 0x003, 0x03d, 0x05b,
        0x02b, 0x00d, 0x1eb, 0x0bf, 0x01b, 0x03b, 0x00f, 0x007,
        0x03f, 0x1bf, 0x015, 0x017, 0x005, 0x037, 0x07b, 0x06b,
        0x0df, 0x05d, 0x1d5, 0x2b7, 0x1bb, 0x2b5, 0x2d7, 0x3b5,
    };
    std::array<int8_t, 1024> decoded;
    decoded.fill(-1);
    for (size_t c = 0; c < codes.size(); ++c) decoded[codes[c]] = static_cast<int8_t>(c);
    return decoded;
}();

using Complex = std::complex<double>;
constexpr int phases = 16;
constexpr int window = 3 * phases / 4;

struct Sample {
    Complex baseband{};
    double rawPower = 0;
};

struct Preamble {
    Complex differential{};
    double power = 0, rawPower = 0;

    void observe(Sample current, Sample previous) {
        constexpr double alpha = 0.16;
        differential += alpha * (current.baseband * std::conj(previous.baseband) - differential);
        power += alpha * (0.5 * (std::norm(current.baseband) + std::norm(previous.baseband)) - power);
        rawPower += alpha * (current.rawPower - rawPower);
    }
};

class Psk final : public Decoder {
public:
    Psk(Config config, Sink sink)
        : sink_(std::move(sink)),
          stride_(sample_rate * (config.kind == Kind::Psk31 ? 4 : config.kind == Kind::Psk63 ? 2 : 1) /
                  (125 * phases)),
          step_(std::polar(1.0, -2 * std::numbers::pi * (config.tone ? config.tone : 1000) / sample_rate)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        for (const double value : pcm) {
            block_.baseband += value * oscillator_;
            block_.rawPower += value * value;
            oscillator_ *= step_;
            if (++inBlock_ == stride_) {
                // Integrate the middle of each symbol to reject broadband
                // noise without averaging across shaped phase reversals.
                const auto& old = blocks_[(phase_ + phases - window) % phases];
                sum_.baseband += block_.baseband - old.baseband;
                sum_.rawPower += block_.rawPower - old.rawPower;
                blocks_[phase_] = block_;
                block_ = {};
                inBlock_ = 0;
                observe(tick - (stride_ * window - 1) / 2);
                phase_ = (phase_ + 1) % phases;
            }
            ++tick;
        }
    }

    // Only a pair of received separator bits may complete a character.
    void finish() override {}

private:
    void observe(int64_t tick) {
        const Sample old = history_[phase_];
        history_[phase_] = sum_;
        if (untilSymbol_ != 0) {
            if (--untilSymbol_ == 0) decide(tick);
        } else {
            preamble_[phase_].observe(sum_, old);
            if (phase_ == phases - 1) acquire();
        }
    }

    void acquire() {
        double peak = 0, valley = 0;
        int best = 0;
        for (int i = 0; i < phases; ++i) {
            const double power = std::norm(preamble_[i].differential);
            if (i == 0 || power < valley) valley = power;
            if (power > peak) {
                peak = power;
                best = i;
            }
        }
        const auto& candidate = preamble_[best];
        const double magnitude = std::sqrt(peak);
        // Idle phase reversals repeat at the baud rate, and their correlation
        // peaks midway between nulls. A tone or uncorrelated noise isn't idle.
        if (magnitude <= 4 * candidate.rawPower || magnitude < 0.65 * candidate.power ||
            candidate.differential.real() > -0.25 * magnitude || valley >= 0.22 * peak) {
            idle_ = 0;
            return;
        }
        if (++idle_ < 5) return;
        rotation_ = -candidate.differential / magnitude;
        signalPower_ = candidate.power;
        previous_ = history_[best];
        untilSymbol_ = best + 1;
    }

    void decide(int64_t tick) {
        const Sample old = previous_;
        previous_ = sum_;
        const double current = std::norm(sum_.baseband);
        const double before = std::norm(old.baseband);
        const double floor = 0.15 * signalPower_;
        const Complex differential = sum_.baseband * std::conj(old.baseband);
        const double aligned = (differential * std::conj(rotation_)).real();
        untilSymbol_ = phases;
        if (current <= std::max(1.5 * sum_.rawPower, floor) ||
            before <= std::max(1.5 * old.rawPower, floor) || aligned * aligned < 0.2 * current * before) {
            framed_ = zero_ = false;
            word_ = 0;
            if (++misses_ == 3) {
                preamble_.fill({});
                untilSymbol_ = idle_ = misses_ = 0;
                timing_ = 0;
            }
            return;
        }
        misses_ = 0;
        const bool one = aligned > 0;
        const Complex measured = (one ? differential : -differential) / std::sqrt(current * before);
        rotation_ += 0.08 * (measured - rotation_);
        rotation_ /= std::abs(rotation_);
        signalPower_ += 0.04 * (current - signalPower_);
        if (!one) trackTiming();
        consume(one, tick);
    }

    void trackTiming() {
        const auto power = [this](int ago) {
            return std::norm(history_[(phase_ + phases - ago) % phases].baseband);
        };
        // A reliable zero has a shaped transition halfway between decisions.
        // Fit the dip near that boundary to follow slow sample-clock drift.
        constexpr int halfway = phases / 2;
        const double early = power(halfway + 2), mid = power(halfway), late = power(halfway - 2);
        const double curvature = early + late - 2 * mid;
        if (curvature <= 0.12 * signalPower_) return;
        timing_ += 0.12 * std::clamp((early - late) / curvature, -2.0, 2.0);
        if (std::abs(timing_) >= 1) {
            const int slip = timing_ > 0 ? 1 : -1;
            untilSymbol_ += slip;
            timing_ -= slip;
        }
    }

    void consume(bool one, int64_t tick) {
        if (one) {
            if (framed_ && word_ < varicode.size()) {
                // Delay appending a single zero until we know it isn't part of 00.
                if (zero_) word_ <<= 1;
                word_ = (word_ << 1) | 1;
            }
            zero_ = false;
            return;
        }
        if (zero_) {
            if (word_ != 0 && word_ < varicode.size() && sink_.text) {
                const int ascii = varicode[word_];
                if (ascii >= 0) {
                    const char c = static_cast<char>(ascii);
                    sink_.text(tick, {&c, 1});
                }
            }
            framed_ = true;
            word_ = 0;
        }
        zero_ = true;
    }

    Sink sink_;
    const int stride_;
    const Complex step_;
    Complex oscillator_{1.0};
    Sample block_, sum_, previous_;
    std::array<Sample, phases> blocks_{};
    std::array<Sample, phases> history_{};
    std::array<Preamble, phases> preamble_{};
    Complex rotation_{};
    double signalPower_ = 0, timing_ = 0;
    int phase_ = 0, inBlock_ = 0, untilSymbol_ = 0, idle_ = 0, misses_ = 0;
    unsigned word_ = 0;
    bool framed_ = false, zero_ = false;
};
} // namespace

std::unique_ptr<Decoder> psk(Config config, Sink sink) {
    return std::make_unique<Psk>(config, std::move(sink));
}
} // namespace zdx::hf
