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

// Soft output ceiling so audio never clips.
double limit(double y) {
    constexpr double knee = 0.7, ceiling = 0.95;
    const double magnitude = std::abs(y);
    if (magnitude <= knee) return y;
    return std::copysign(knee + (ceiling - knee) * std::tanh((magnitude - knee) / (ceiling - knee)), y);
}

double smoothing(double seconds) { return 1 - std::exp(-1.0 / (sample_rate * seconds)); }

// SSB: hang AGC. Voice peaks set the gain at once; the gain holds for 1 s
// after the last peak (anything within 6 dB of it), then recovers at about
// 14 dB/s. Pauses between words therefore stay at their own level instead of
// being lifted to speech volume (the earlier 30 ms release did that: on a live
// 40 m contact the audio level moved 1.8 dB while the signal swung 19.5 dB).
struct HangAgc {
    static constexpr double target = 0.18;
    static constexpr double max_gain = 40.0;
    static constexpr double min_gain = 0.02;
    static constexpr int hang = sample_rate;     // 1 s
    const double decay = smoothing(0.6);         // 8.7 dB per time constant
    const double attack = smoothing(0.005);
    const double rise = smoothing(0.05);
    double env = 0, gain = 1.0;
    int hold = 0;
    double run(double x) {
        const double level = std::abs(x);
        if (level >= env) { env = level; hold = hang; }
        else if (level >= 0.5 * env) hold = hang;
        else if (hold > 0) --hold;
        else env += (level - env) * decay;
        const double want = std::clamp(target / std::max(env, 1e-9), min_gain, max_gain);
        gain += (want - gain) * (want < gain ? attack : rise);
        return limit(x * gain);
    }
    void reset() { env = 0; gain = 1.0; hold = 0; }
};

// AM and synchronous AM: gain from the carrier, averaged over 40 ms, so the
// programme keeps its own loudness changes while fading is followed (a 9:1
// fade at 0.5 Hz stays within 1.33:1; 60 ms lags it to 1.52:1). The cost is
// about 4% gain ripple at 100 Hz audio. 100%
// modulation peaks at 0.6. The boost cap matches the SSB AGC's: full output
// from the same weakest input.
struct CarrierAgc {
    static constexpr double full_scale = 0.6;
    static constexpr double max_gain = HangAgc::max_gain * full_scale / HangAgc::target;
    static constexpr double min_gain = HangAgc::min_gain;
    const double follow = smoothing(0.04);
    double carrier = -1;
    double run(double audio, double level) {
        carrier = carrier < 0 ? level : carrier + (level - carrier) * follow;
        return limit(audio * std::clamp(full_scale / std::max(carrier, 1e-9), min_gain, max_gain));
    }
    void reset() { carrier = -1; }
};

// Synchronous AM: a second-order PLL (25 Hz natural frequency, damping 0.707)
// locks to the carrier; the in-phase arm is the audio. Unlike the envelope it
// stays undistorted when selective fading takes the carrier below the
// sidebands. The phase error is the quadrature arm over the carrier magnitude
// (a 10 ms average of the derotated signal, where symmetric sidebands cancel),
// limited to +/-1: an atan2 detector would read 180 degrees whenever an
// overmodulated in-phase arm goes negative. Lock: the cosine of that average
// phasor's angle, averaged over 0.2 s, above 0.8 to lock and below 0.5 to lose
// it. Unlocked, the envelope is used.
struct CarrierPll {
    const double wn = 2 * pi * 25 / sample_rate;
    const double proportional = 2 * 0.707 * wn, integral = wn * wn;
    const double max_freq = 2 * pi * 300 / sample_rate;
    const double track = smoothing(0.01), average = smoothing(0.2);
    double phase = 0, freq = 0, carrier_i = 0, carrier_q = 0, quality = 0, q = 0;
    bool locked = false;
    // Returns the in-phase arm; q keeps the quadrature arm.
    double run(double re, double im) {
        const double c = std::cos(phase), s = std::sin(phase);
        const double i = re * c + im * s;
        q = im * c - re * s;
        carrier_i += (i - carrier_i) * track;
        carrier_q += (q - carrier_q) * track;
        const double magnitude = std::max(std::hypot(carrier_i, carrier_q), 1e-12);
        const double error = std::clamp(q / magnitude, -1.0, 1.0);
        freq = std::clamp(freq + integral * error, -max_freq, max_freq);
        phase = std::remainder(phase + freq + proportional * error, 2 * pi);
        quality += (carrier_i / magnitude - quality) * average;
        locked = locked ? quality > 0.5 : quality > 0.8;
        return i;
    }
    void reset() { phase = freq = carrier_i = carrier_q = quality = q = 0; locked = false; }
};

} // namespace

struct ListenDemod::State final : detail::IqChannel {
    State(Tuning t, UsbDemod::Sink output, ListenStatus status)
        : IqChannel(std::move(output)), demod(t.demod), status(std::move(status)),
          taps(bandpass(t.demod==Demod::USB?t.low():-t.cut,
                        t.demod==Demod::LSB?-t.low():t.cut)),
          side(bandpass(t.demod==Demod::SAML?-t.cut:t.low(), t.demod==Demod::SAML?-t.low():t.cut)) {
        highpass.init(t.low());
    }

    const Demod demod;
    const ListenStatus status;
    const Taps taps;
    // SAM-U/SAM-L: after the PLL the carrier sits at 0 Hz, so a complex
    // filter on the derotated signal keeps one sideband and rejects
    // interference on the other (10 ms more delay). Twice its real part is
    // the audio at the level of both sidebands together.
    const Taps side;
    std::array<IQ,2*std::tuple_size_v<Taps>> derotated{};
    size_t position=0;
    HighPass highpass;
    HangAgc hang_agc;
    CarrierAgc carrier_agc;
    CarrierPll pll;
    std::optional<bool> reported;

    void reset_detector() override {
        highpass.reset();
        hang_agc.reset();
        carrier_agc.reset();
        pll.reset();
        derotated.fill({});
        position=0;
    }

    void detect(const IQ* samples,std::span<int16_t> output) override {
        for (auto& pcm:output) {
            double value;
            if (demod==Demod::USB || demod==Demod::LSB) value=hang_agc.run(highpass.run(sideband(samples,taps)));
            else {
                // AM has a symmetric real filter. Reject adjacent carriers
                // before detection so they cannot beat into audio.
                float re=0,im=0;
                for (size_t j=0;j<taps.size();++j) {
                    re+=samples[j].real()*taps[j].real();
                    im+=samples[j].imag()*taps[j].real();
                }
                const double envelope=std::hypot(re,im);
                double detected=envelope;
                if (synchronous(demod)) {
                    const double in_phase=pll.run(re,im);
                    double audio=in_phase;
                    if (demod!=Demod::SAM) {
                        // Mirror each sample so the newest window is contiguous.
                        constexpr size_t n=std::tuple_size_v<Taps>;
                        const IQ z(static_cast<float>(in_phase),static_cast<float>(pll.q));
                        derotated[position]=derotated[position+n]=z;
                        position=(position+1)%n;
                        audio=2*sideband(derotated.data()+position,side);
                    }
                    if (pll.locked) detected=audio;
                }
                value=carrier_agc.run(highpass.run(detected),envelope);
            }
            ++samples;
            pcm=static_cast<int16_t>(std::lround(32767*value));
        }
        if (synchronous(demod) && status && reported!=pll.locked) {
            reported=pll.locked;
            status(pll.locked?"LK:1":"LK:0");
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
    case Demod::USB: case Demod::LSB: case Demod::SAM: case Demod::SAMU: case Demod::SAML: return in(100000,30000000);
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
    case Demod::AM: case Demod::SAM: case Demod::SAMU: case Demod::SAML: return am;
    case Demod::NFM: return nfm;
    case Demod::WFM: return wfm;
    default: return sideband;
    }
}

int default_cut(Demod demod) {
    switch (demod) {
    case Demod::AM: case Demod::SAM: case Demod::SAMU: case Demod::SAML: return 4000;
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
    else state=std::make_unique<State>(tuning,std::move(sink),std::move(options.status));
}
ListenDemod::~ListenDemod()=default;
bool ListenDemod::push(uint32_t seq,double rate,int64_t tick,std::span<const IQ> samples) {
    return fm?fm->push(seq,rate,tick,samples):state->push(seq,rate,tick,samples);
}
void ListenDemod::finish() { if (fm) fm->finish(); else state->finish(); }
double ListenDemod::noise() const { return fm?fm->noise():0; }
} // namespace zdx
