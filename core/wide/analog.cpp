#include "wide.hpp"
#include "core/fm.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace zdx::hf {
namespace {
using Complex = fm::Complex;
using fm::Lowpass;
using fm::tau;

class Analog final : public IQDecoder {
    Kind kind_;
    int rate_;
    int64_t start_;
    Sink sink_;
    std::optional<Lowpass<2, Complex>> channel_;
    std::optional<fm::Rds> rds_;
    Lowpass<4> audio_lowpass_;
    const double fm_scale_, dc_alpha_, deemphasis_alpha_;
    Complex previous_iq_{};
    bool first_ = true;
    double dc_ = 0, deemphasized_ = 0, previous_audio_ = 0;
    int64_t sample_ = 0, audio_phase_ = 0;
    std::array<int16_t, 256> audio_{};
    size_t audio_size_ = 0;

    double demodulate(Complex x) {
        if (channel_) x = channel_->push(x);
        if (kind_ == Kind::Am) return std::abs(x);
        const Complex p = previous_iq_;
        previous_iq_ = x;
        if (first_) return 0;
        return fm_scale_ * std::atan2(x.imag() * p.real() - x.real() * p.imag(),
                                      x.real() * p.real() + x.imag() * p.imag());
    }

    void audio(double baseband) {
        dc_ += dc_alpha_ * (baseband - dc_);
        double x = baseband - dc_;
        if (kind_ == Kind::Wfm) {
            deemphasized_ += deemphasis_alpha_ * (x - deemphasized_);
            x = deemphasized_;
        }
        x = audio_lowpass_.push(x);
        audio_phase_ += sample_rate;
        if (audio_phase_ >= rate_) {
            audio_phase_ -= rate_;
            const double interpolated = x + (previous_audio_ - x) * (double(audio_phase_) / sample_rate);
            audio_[audio_size_++] = static_cast<int16_t>(std::lround(std::clamp(32768 * interpolated, -32768.0, 32767.0)));
            if (audio_size_ == audio_.size()) finish();
        }
        previous_audio_ = x;
    }

public:
    // ITU-R BS.450-4: broadcast FM deviates up to ±75 kHz, and the
    // transmitter's 50/75 us pre-emphasis is undone after discrimination.
    Analog(Config config, int rate, int64_t start, Sink sink)
        : kind_(config.kind), rate_(rate), start_(start), sink_(std::move(sink)),
          audio_lowpass_(rate, kind_ == Kind::Nfm ? 3000 : 4000),
          fm_scale_(rate / (tau * (kind_ == Kind::Wfm ? 75000 : 2500))),
          dc_alpha_(-std::expm1(-tau * 40 / rate)),
          deemphasis_alpha_(kind_ == Kind::Wfm ? -std::expm1(-1e6 / (double(rate) * config.deemphasis)) : 0) {
        if (kind_ != Kind::Wfm) channel_.emplace(rate, kind_ == Kind::Am ? 4800 : 6000);
        else if (sink_.report)
            rds_.emplace(rate, [this](const fm::RdsGroup& g) { sink_.report({g.tick, "RDS", fm::Rds::text(g), std::nullopt}); });
    }

    void push(std::span<const uint8_t> cu8) override {
        if (!sink_.audio && !rds_) return;
        for (size_t i = 0; i + 1 < cu8.size(); i += 2, ++sample_) {
            const double baseband = demodulate({(cu8[i] - 127.5) / 128, (cu8[i + 1] - 127.5) / 128});
            first_ = false;
            if (rds_) rds_->push(baseband, sample_, start_);
            if (sink_.audio) audio(baseband);
        }
    }

    void finish() override {
        if (audio_size_) {
            sink_.audio(std::span{audio_.data(), audio_size_});
            audio_size_ = 0;
        }
        // A capture can end mid-group. Do not extend the multiplex with
        // invented samples to extract more data from the RDS filter.
    }
};
} // namespace

std::unique_ptr<IQDecoder> analog(Config config, int rate, int64_t start_tick, Sink sink) {
    switch (config.kind) {
    case Kind::Wfm:
        if (rate < 240000) throw std::invalid_argument("WFM/RDS needs centered CU8 at 240000 samples/s or higher");
        if (config.deemphasis != 50 && config.deemphasis != 75)
            throw std::invalid_argument("WFM de-emphasis must be 50 or 75 microseconds");
        break;
    case Kind::Am:
    case Kind::Nfm:
        if (rate < 48000) throw std::invalid_argument("AM/NFM needs centered CU8 at 48000 samples/s or higher");
        break;
    default:
        throw std::invalid_argument("Not an analog CU8 mode");
    }
    return std::make_unique<Analog>(config, rate, start_tick, std::move(sink));
}
} // namespace zdx::hf
