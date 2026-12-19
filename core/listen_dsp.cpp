#include "core/listen.hpp"
#include "core/fm.hpp"
#include "core/iq_channel.hpp"

#include <algorithm>
#include <atomic>
#include <numbers>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>

namespace zdx {

namespace {

constexpr double pi=std::numbers::pi;

// Second-order Butterworth high-pass removes AM carrier DC and sub-audio
// rumble. Coefficients are kept in double for the low 50 Hz corner.
struct HighPass {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1 = 0, z2 = 0;
    void init(double cutoff, double q = std::sqrt(0.5), double rate = sample_rate) {
        double w = 2 * pi * cutoff / rate;
        double cos = std::cos(w);
        double alpha = std::sin(w) / (2 * q);
        double a0 = 1 + alpha;
        b0 = (1 + cos) / 2 / a0;
        b1 = -(1 + cos) / a0;
        b2 = b0;
        a1 = -2 * cos / a0;
        a2 = (1 - alpha) / a0;
        z1 = z2 = 0;
    }
    double run(double x) {
        double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() { z1 = z2 = 0; }
};

// Bounded peak AGC: instant envelope attack with slow decay, smoothed gain,
// limited boost and cut, plus a soft output ceiling so audio never clips.
struct Agc {
    static constexpr double target = 0.18;
    static constexpr double max_gain = 40.0;
    static constexpr double min_gain = 0.02;
    double env = 0;
    double gain = 1.0;
    double env_release = 1 - std::exp(-1.0 / (sample_rate * 0.05));
    double gain_attack = 1 - std::exp(-1.0 / (sample_rate * 0.005));
    double gain_release = 1 - std::exp(-1.0 / (sample_rate * 0.03));
    double run(double x) {
        double level = std::abs(x);
        env = level > env ? level : env + (level - env) * env_release;
        double want = target / std::max(env, 1e-6);
        want = std::clamp(want, min_gain, max_gain);
        double rate = want < gain ? gain_attack : gain_release;
        gain += (want - gain) * rate;
        double y = x * gain;
        constexpr double knee = 0.7, ceiling = 0.95;
        double magnitude = std::abs(y);
        if (magnitude > knee) {
            double limited = knee + (ceiling - knee) *
                std::tanh((magnitude - knee) / (ceiling - knee));
            y = std::copysign(limited, y);
        }
        return y;
    }
    void reset() { env = 0; gain = 1.0; }
};

} // namespace

struct ListenDemod::State final : detail::IqChannel {
    State(Tuning t, UsbDemod::Sink output)
        : IqChannel(std::move(output)), envelope(t.demod==Demod::AM),
          taps(bandpass(t.demod==Demod::USB?t.low():-t.cut,
                        t.demod==Demod::LSB?-t.low():t.cut)) {
        highpass.init(t.low());
    }

    const bool envelope;
    const Taps taps;
    HighPass highpass;
    Agc agc;

    void reset_detector() override {
        highpass.reset();
        agc.reset();
    }

    void detect(const IQ* samples,std::span<int16_t> output) override {
        for (auto& pcm:output) {
            double value;
            if (envelope) {
                // AM has a symmetric real filter. Reject adjacent carriers
                // before envelope detection so they cannot beat into audio.
                float re=0,im=0;
                for (size_t j=0;j<taps.size();++j) {
                    re+=samples[j].real()*taps[j].real();
                    im+=samples[j].imag()*taps[j].real();
                }
                value=std::hypot(re,im);
            } else value=sideband(samples,taps);
            ++samples;
            pcm=static_cast<int16_t>(std::lround(32767*agc.run(highpass.run(value))));
        }
    }
};

namespace {
// NFM and broadcast FM at the source rate, not through the 12 kHz channel:
// a 25 kHz NFM channel and a 200 kHz broadcast channel do not fit in it.
//
// NFM: 4-pole channel filter (half the RF bandwidth), decimation to about
// 48 kHz, discriminator, 750 us de-emphasis (TIA-603; ETSI land mobile and
// marine also pre-emphasize 6 dB/octave), 3 kHz audio low-pass, 300 Hz
// high-pass against CTCSS tones and a noise squelch.
// WFM: decimation to about 240 kHz (no channel filter at that rate),
// discriminator, RDS from the multiplex, 50/75 us de-emphasis (ITU-R BS.450)
// and 4 kHz audio. Audio is mono 12 kHz either way.
class FmChannel {
public:
    FmChannel(Tuning t,UsbDemod::Sink sink,ListenOptions o)
        : tuning_(t),sink_(std::move(sink)),status_(std::move(o.status)),squelch_(o.squelch),
          deemphasis_us_(t.demod==Demod::NFM?750:o.itu_region==2?75:50),shift_(o.shift_hz),
          tap_(o.data?o.tap:DataTap::None),data_sink_(std::move(o.data)) {
        if (tap_!=DataTap::None && t.demod!=Demod::NFM) throw std::invalid_argument("Data tap applies to NFM only");
    }

    bool push(uint32_t seq,double rate,int64_t tick,std::span<const IQ> iq) {
        const int need=listen_rate(tuning_,tap_);
        if (!std::isfinite(rate) || rate<need)
            throw std::invalid_argument("IQ rate below "+std::to_string(need)+" Hz for "+label(tuning_.demod));
        if (expected_ && (*expected_!=seq || rate_!=rate)) reset();
        if (!expected_) start(rate,tick);
        expected_=seq+1u;
        for (const auto& s:iq) {
            fm::Complex x{s.real(),s.imag()};
            if (shift_) {
                // Bring the dial, shift_ Hz below the stream center, to zero.
                x*=lo_;
                lo_*=lo_step_;
                if (++lo_count_==4096) { lo_/=std::abs(lo_); lo_count_=0; }
            }
            if (channel_) x=channel_->push(x);
            if (++phase_<decimation_) continue;
            phase_=0;
            if (!sample(x)) return false;
        }
        return true;
    }

    void finish() {
        if (expected_ && filled_) emit();
        if (expected_ && data_filled_) emit_data();
        reset();
    }

    // The 4 kHz-and-up discriminator noise as a fraction of half the channel
    // bandwidth: 0.5-0.7 with no carrier, near zero for an unmodulated one.
    double noise() const { return std::sqrt(noise_power_)/(tuning_.cut/2.0); }

private:
    struct Stage {
        double rate;
        fm::Lowpass<4> audio;
        std::optional<fm::Rds> rds;
    };

    void start(double rate,int64_t tick) {
        rate_=rate;
        tick_=tick;
        if (shift_>=rate/2) throw std::invalid_argument("FM tuning offset beyond the IQ bandwidth");
        lo_={1,0};
        lo_step_=std::polar(1.0,fm::tau*shift_/rate);
        lo_count_=0;
        const bool nfm=tuning_.demod==Demod::NFM;
        const double target=nfm?48000.0:tuning_.channel_rate();
        decimation_=std::max(1,int(rate/target));
        const double rc=rate/decimation_;
        if (nfm) channel_.emplace(int(std::lround(rate)),tuning_.cut/2.0);
        else if (decimation_>1) channel_.emplace(int(std::lround(rate)),110000);
        else channel_.reset();
        stage_.emplace(Stage{rc,{int(std::lround(rc)),double(tuning_.high())},{}});
        // 4th-order Butterworth high-pass at 4 kHz for the squelch noise.
        noise_high_[0].init(4000,0.5412,rc);
        noise_high_[1].init(4000,1.3066,rc);
        // Start closed, as if the channel held only noise.
        noise_power_=std::pow(no_carrier*tuning_.cut/2,2);
        if (!nfm && status_)
            stage_->rds.emplace(int(std::lround(rc)),[this](const fm::RdsGroup& g){ rds(g); });
        scale_=rc/(fm::tau*tuning_.deviation());
        deemphasis_alpha_=-std::expm1(-1e6/(rc*deemphasis_us_));
        // De-emphasis attenuates a 1 kHz tone by |1+j*2*pi*1000*tau|; restore
        // it so 60% of peak deviation at 1 kHz plays at about -14 dBFS.
        gain_=0.33*std::hypot(1.0,fm::tau*1000*deemphasis_us_*1e-6);
        // NFM: 4th-order Butterworth (Q 0.541 and 1.307), about 38 dB down
        // at the 100 Hz middle of the CTCSS range.
        if (tuning_.demod==Demod::NFM) {
            highpass_.init(tuning_.low(),0.5412);
            highpass2_.init(tuning_.low(),1.3066);
        } else highpass_.init(tuning_.low());
        // The data tap: Flat12 keeps 5 kHz for AFSK; Flat48 relies on the
        // channel filter (at most 8 kHz) ahead of the 48 kHz resampling.
        data_rate_=tap_==DataTap::Flat48?48000:sample_rate;
        data_tick_=tap_==DataTap::Flat48?tick*4:tick;
        if (tap_==DataTap::Flat12) data_low_.emplace(int(std::lround(rc)),5000);
        else data_low_.reset();
    }

    void reset() {
        if (expected_) { ++sequence_; ++data_sequence_; }
        expected_.reset();
        data_phase_=0;
        previous_data_=0;
        data_filled_=0;
        channel_.reset();
        stage_.reset();
        previous_={};
        first_=true;
        phase_=0;
        out_phase_=0;
        previous_audio_=0;
        deemphasized_=0;
        dc_=0;
        filled_=0;
        for (auto& f:noise_high_) f.reset();
        hang_=0;
        sample_=0;
        if (open_ && tuning_.demod==Demod::NFM) report_squelch(false);
        open_=false;
    }

    bool sample(fm::Complex x) {
        auto& st=*stage_;
        const fm::Complex p=previous_;
        previous_=x;
        if (first_) { first_=false; return true; }
        const double radians=std::atan2(x.imag()*p.real()-x.real()*p.imag(),x.real()*p.real()+x.imag()*p.imag());
        const double baseband=radians*scale_;
        if (st.rds) st.rds->push(baseband,sample_,tick_);
        ++sample_;
        if (tuning_.demod==Demod::NFM) squelch(radians*st.rate/fm::tau);
        // Remove the carrier offset (tuning and oscillator error) before audio.
        dc_+=dc_alpha*(baseband-dc_);
        if (tap_!=DataTap::None && !data(baseband-dc_)) return false;
        deemphasized_+=deemphasis_alpha_*((baseband-dc_)-deemphasized_);
        const double audio=st.audio.push(deemphasized_);
        out_phase_+=sample_rate/st.rate;
        bool ok=true;
        if (out_phase_>=1) {
            out_phase_-=1;
            // Linear interpolation back to the output instant.
            const double y=audio+(previous_audio_-audio)*(out_phase_*st.rate/sample_rate);
            double value=highpass_.run(y*gain_);
            if (tuning_.demod==Demod::NFM) value=highpass2_.run(value);
            if (tuning_.demod==Demod::NFM && !open_ && squelch_enabled()) value=0;
            constexpr double knee=0.7,ceiling=0.95;
            if (std::abs(value)>knee)
                value=std::copysign(knee+(ceiling-knee)*std::tanh((std::abs(value)-knee)/(ceiling-knee)),value);
            pcm_[filled_++]=int16_t(std::lround(32767*value));
            if (filled_==pcm_.size()) ok=emit();
        }
        previous_audio_=audio;
        return ok;
    }

    bool squelch_enabled() const { return !squelch_ || squelch_->load(std::memory_order_relaxed); }

    // Flat discriminator for data decoders: no de-emphasis, voice filters or
    // squelch. Full deviation maps to half scale.
    bool data(double flat) {
        const auto& st=*stage_;
        const double x=data_low_?data_low_->push(flat):flat;
        bool ok=true;
        data_phase_+=data_rate_/st.rate;
        if (data_phase_>=1) {
            data_phase_-=1;
            const double y=x+(previous_data_-x)*(data_phase_*st.rate/data_rate_);
            data_pcm_[data_filled_++]=int16_t(std::lround(16383*std::clamp(y,-2.0,2.0)));
            if (data_filled_==data_pcm_.size()) ok=emit_data();
        }
        previous_data_=x;
        return ok;
    }

    bool emit_data() {
        const auto n=data_filled_;
        data_filled_=0;
        const bool ok=data_sink_(data_sequence_++,data_tick_,{data_pcm_.data(),n});
        data_tick_+=int64_t(n);
        return ok;
    }

    // Noise squelch on the discriminator output above 4 kHz, which voice
    // (limited to 3 kHz by the transmitter) leaves almost empty when a carrier
    // is present. Opens within about 20 ms, closes after 250 ms of noise.
    void squelch(double hz) {
        auto& st=*stage_;
        const double high=noise_high_[1].run(noise_high_[0].run(hz));
        noise_power_+=(high*high-noise_power_)*(1-std::exp(-1/(st.rate*0.02)));
        const double level=noise();
        if (level<open_below) {
            hang_=int(st.rate/4);
            if (!open_) report_squelch(true);
        } else if (open_ && level>close_above && --hang_<=0) report_squelch(false);
    }

    void report_squelch(bool open) {
        open_=open;
        if (status_) status_(open?"SQ:1":"SQ:0");
    }

    void rds(const fm::RdsGroup& g) {
        static constexpr char hex[]="0123456789ABCDEF";
        std::string text="PI:";
        for (int shift=12;shift>=0;shift-=4) text+=hex[(g.pi>>shift)&15];
        if (!g.ps.empty()) text+=" PS:"+g.ps;
        else if (rds_text_.starts_with(text)) return; // keep the last full name
        if (text==rds_text_) return;
        rds_text_=text;
        status_(text);
    }

    bool emit() {
        const auto n=filled_;
        filled_=0;
        const bool ok=sink_(sequence_++,tick_,{pcm_.data(),n});
        tick_+=int64_t(n);
        return ok;
    }

public:
    // Squelch thresholds on noise(), with 3 dB of hysteresis. Qualified live
    // on 19 December 2026 (RTL-SDR and Airspy One SpyServers, 25-39 kS/s):
    // empty channels never read below 0.49 in either filter; NOAA weather
    // voice read 0.12-0.24, as speech itself puts energy above 4 kHz.
    static constexpr double no_carrier=1.0;
    static constexpr double open_below=0.28;
    static constexpr double close_above=0.40;

private:
    static constexpr double dc_alpha=1.0/4096;
    const Tuning tuning_;
    UsbDemod::Sink sink_;
    ListenStatus status_;
    const std::atomic<bool>* squelch_;
    const int deemphasis_us_;
    const int shift_;
    const DataTap tap_;
    UsbDemod::Sink data_sink_;
    std::optional<fm::Lowpass<4>> data_low_;
    double data_rate_=0,data_phase_=0,previous_data_=0;
    int64_t data_tick_=0;
    uint32_t data_sequence_=0;
    std::array<int16_t,1024> data_pcm_{};
    size_t data_filled_=0;
    fm::Complex lo_{1,0},lo_step_{1,0};
    int lo_count_=0;
    std::optional<uint32_t> expected_;
    uint32_t sequence_=0;
    double rate_=0,scale_=0,gain_=0,deemphasis_alpha_=0;
    int decimation_=1,phase_=0;
    std::optional<fm::Lowpass<4,fm::Complex>> channel_;
    std::optional<Stage> stage_;
    HighPass highpass_,highpass2_;
    std::array<HighPass,2> noise_high_;
    fm::Complex previous_{};
    bool first_=true,open_=false;
    double out_phase_=0,previous_audio_=0,deemphasized_=0,dc_=0,noise_power_=0;
    int hang_=0;
    int64_t tick_=0,sample_=0;
    std::string rds_text_;
    std::array<int16_t,1024> pcm_{};
    size_t filled_=0;
};
} // namespace

struct ListenDemod::Fm : FmChannel { using FmChannel::FmChannel; };

std::optional<std::pair<int,int>> demod_range(Demod demod,int dial) {
    auto in=[dial](int low,int high)->std::optional<std::pair<int,int>> {
        if (dial>=low && dial<=high) return std::pair{low,high};
        return std::nullopt;
    };
    switch (demod) {
    case Demod::AM: if (auto r=in(100000,30000000)) return r; return in(118000000,137000000);
    case Demod::USB: case Demod::LSB: return in(100000,30000000);
    // The civil airband is AM only.
    case Demod::NFM: if (auto r=in(25000000,117999999)) return r; return in(137000001,1000000000);
    case Demod::WFM: return in(64000000,108000000);
    }
    return std::nullopt;
}

std::vector<Demod> demods_at(int dial) {
    std::vector<Demod> out;
    for (auto d:demods) if (demod_range(d,dial)) out.push_back(d);
    return out;
}

std::span<const int> Tuning::cuts() const {
    static constexpr int am[]{2500,3200,4000},sideband[]{2000,2400,3000},nfm[]{11000,16000},wfm[]{200000};
    switch (demod) {
    case Demod::AM: return am;
    case Demod::NFM: return nfm;
    case Demod::WFM: return wfm;
    default: return sideband;
    }
}

int default_cut(Demod demod) {
    switch (demod) {
    case Demod::AM: return 4000;
    case Demod::NFM: return 16000;
    case Demod::WFM: return 200000;
    default: return 2400;
    }
}

ListenDemod::ListenDemod(Tuning tuning,UsbDemod::Sink sink,ListenOptions options) {
    if (!tuning.valid()) throw std::invalid_argument("Invalid listening tuning");
    if ((options.shift_hz || options.tap!=DataTap::None) && !tuning.fm())
        throw std::invalid_argument("Tuning offset and data tap apply to FM only");
    if (tuning.fm()) fm=std::make_unique<Fm>(tuning,std::move(sink),std::move(options));
    else state=std::make_unique<State>(tuning,std::move(sink));
}
ListenDemod::~ListenDemod()=default;
bool ListenDemod::push(uint32_t seq,double rate,int64_t tick,std::span<const IQ> samples) {
    return fm?fm->push(seq,rate,tick,samples):state->push(seq,rate,tick,samples);
}
void ListenDemod::finish() { if (fm) fm->finish(); else state->finish(); }
double ListenDemod::noise() const { return fm?fm->noise():0; }
} // namespace zdx
