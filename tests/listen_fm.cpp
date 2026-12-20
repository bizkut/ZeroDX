// Live NFM/WFM listening path (ListenDemod) on synthetic complex IQ.
#include "core/listen.hpp"
#include "core/types.hpp"
#include "fm_signal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace zdx;
namespace {
constexpr double tau = 2 * std::numbers::pi;
void require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }

struct Signal {
    double amplitude = 0.5, offset = 0;            // carrier level and offset from the dial (Hz)
    std::function<double(double)> deviation;       // instantaneous deviation (Hz) at time t
};

// Sum of FM carriers plus complex Gaussian noise (sigma per quadrature).
std::vector<IQ> synth(int rate, double seconds, const std::vector<Signal>& signals, double sigma, unsigned seed = 1) {
    std::vector<IQ> out(size_t(rate * seconds));
    std::mt19937 rng(seed);
    std::normal_distribution<double> noise(0, sigma);
    std::vector<double> phase(signals.size(), 0.3);
    for (size_t i = 0; i < out.size(); ++i) {
        const double t = double(i) / rate;
        std::complex<double> x{noise(rng), noise(rng)};
        for (size_t k = 0; k < signals.size(); ++k) {
            const auto& s = signals[k];
            phase[k] += tau * (s.offset + (s.deviation ? s.deviation(t) : 0)) / rate;
            x += std::polar(s.amplitude, phase[k]);
        }
        out[i] = IQ(float(x.real()), float(x.imag()));
    }
    return out;
}

struct Output {
    std::vector<int16_t> pcm;
    std::vector<std::string> status;
    std::vector<uint32_t> sequences;
    double noise = 0;
};

Output run(Tuning t, int rate, const std::vector<IQ>& iq, const std::atomic<bool>* squelch = nullptr,
           int region = 0, size_t gap_at = 0, int shift = 0) {
    Output out;
    ListenDemod demod(t, [&](uint32_t seq, int64_t, std::span<const int16_t> pcm) {
        out.sequences.push_back(seq);
        out.pcm.insert(out.pcm.end(), pcm.begin(), pcm.end());
        return true;
    }, {[&](std::string_view s) { out.status.emplace_back(s); }, region, squelch, shift});
    const size_t block = size_t(rate / 50);
    uint32_t seq = 0;
    for (size_t i = 0; i < iq.size(); i += block, ++seq) {
        if (gap_at && i >= gap_at && i < gap_at + block) ++seq; // one lost packet
        demod.push(seq, rate, 0, std::span(iq).subspan(i, std::min(block, iq.size() - i)));
    }
    out.noise = demod.noise();
    demod.finish();
    return out;
}

// Amplitude (0..1 full scale) of a tone in the 12 kHz output, after `skip` s.
double tone(const std::vector<int16_t>& pcm, double hz, double skip = 0.3) {
    const size_t start = size_t(skip * sample_rate);
    double re = 0, im = 0;
    size_t n = 0;
    for (size_t i = start; i < pcm.size(); ++i, ++n) {
        re += pcm[i] * std::cos(tau * hz * double(i) / sample_rate);
        im += pcm[i] * std::sin(tau * hz * double(i) / sample_rate);
    }
    return n ? 2 * std::hypot(re, im) / n / 32768 : 0;
}

double db(double a, double b) { return 20 * std::log10(std::max(a, 1e-9) / std::max(b, 1e-9)); }

bool has(const std::vector<std::string>& v, const std::string& s) {
    return std::ranges::any_of(v, [&](const std::string& x) { return x.find(s) != std::string::npos; });
}

void nfm_audio() {
    // 1 kHz at 60% of 5 kHz deviation plus a 100 Hz CTCSS tone at 500 Hz.
    const Signal voice{0.5, 0, [](double t) { return 3000 * std::sin(tau * 1000 * t) + 500 * std::sin(tau * 100 * t); }};
    for (int rate : {48000, 240000, 300000}) {
        const auto out = run({Demod::NFM, 156800000, 16000}, rate, synth(rate, 1.5, {voice}, 0.01));
        const double a = tone(out.pcm, 1000), ctcss = tone(out.pcm, 100);
        require(a > 0.12 && a < 0.35, "NFM 1 kHz level " + std::to_string(a) + " at " + std::to_string(rate));
        require(db(a, ctcss) > 25, "CTCSS not removed at " + std::to_string(rate) + ": " + std::to_string(db(a, ctcss)) + " dB");
        require(has(out.status, "SQ:1"), "squelch did not open on a clean carrier");
        std::cout << "NFM 25k @" << rate << ": 1 kHz " << a << ", CTCSS -" << db(a, ctcss) << " dB, noise "
                  << out.noise << '\n';
    }
    // 12.5 kHz channel: 60% of 2.5 kHz deviation, at the 24 kHz minimum rate,
    // 600 Hz off the dial (oscillator error).
    const Signal narrow{0.5, 600, [](double t) { return 1500 * std::sin(tau * 1000 * t); }};
    const auto out = run({Demod::NFM, 446006250, 11000}, 24000, synth(24000, 1.5, {narrow}, 0.01));
    const double a = tone(out.pcm, 1000);
    require(a > 0.12 && a < 0.35, "NFM 12.5k level " + std::to_string(a));
    require(tone(out.pcm, 0.5) < 0.02, "carrier offset leaked into audio as DC");
}

void adjacent_channel() {
    // Wanted 25 kHz channel at the dial, a 20 dB stronger neighbour at +25 kHz.
    const int rate = 240000;
    const Signal wanted{0.05, 0, [](double t) { return 3000 * std::sin(tau * 1000 * t); }};
    const Signal neighbour{0.5, 25000, [](double t) { return 3000 * std::sin(tau * 2000 * t); }};
    const auto out = run({Demod::NFM, 156800000, 16000}, rate, synth(rate, 1.5, {wanted, neighbour}, 0.001));
    const double a = tone(out.pcm, 1000), b = tone(out.pcm, 2000);
    require(db(a, b) > 20, "adjacent channel at +25 kHz: " + std::to_string(db(a, b)) + " dB");
    std::cout << "adjacent +25 kHz, 20 dB stronger: wanted " << db(a, b) << " dB above\n";
}

void squelch() {
    const int rate = 48000;
    const auto noise = synth(rate, 2.0, {}, 0.05, 7);
    auto closed = run({Demod::NFM, 145500000, 16000}, rate, noise);
    require(!has(closed.status, "SQ:1"), "squelch opened on noise (level " + std::to_string(closed.noise) + ")");
    require(std::ranges::all_of(closed.pcm, [](int16_t s) { return s == 0; }), "noise passed a closed squelch");
    std::atomic<bool> off{false};
    auto open = run({Demod::NFM, 145500000, 16000}, rate, noise, &off);
    require(tone(open.pcm, 1500) > 0 && std::ranges::any_of(open.pcm, [](int16_t s) { return s != 0; }),
            "squelch off must pass noise");
    std::cout << "noise only: squelch level " << closed.noise << '\n';
    // Carrier-to-noise in the 16 kHz channel; noise power 2*sigma^2*16k/48k.
    for (double cnr : {0.0, 6.0, 10.0, 15.0, 20.0, 30.0}) {
        const double sigma = 0.05, channel_noise = 2 * sigma * sigma * 16000.0 / rate;
        const double amp = std::sqrt(channel_noise * std::pow(10, cnr / 10));
        const Signal s{amp, 0, [](double t) { return 3000 * std::sin(tau * 1000 * t); }};
        auto out = run({Demod::NFM, 145500000, 16000}, rate, synth(rate, 1.5, {s}, sigma, 9));
        const bool opened = has(out.status, "SQ:1");
        std::cout << "CNR " << cnr << " dB: squelch level " << out.noise << (opened ? " open" : " closed") << '\n';
        if (cnr >= 15) require(opened, "squelch stayed closed at CNR " + std::to_string(cnr) + " dB");
        if (cnr <= 0) require(!opened, "squelch opened at CNR 0 dB");
    }
}

// RTL dongles tuned for NFM sit 60 kHz above the dial: their DC spike (an
// unmodulated carrier at the stream center) must not hold the squelch open.
void dc_spike() {
    const int rate = 240000, shift = 60000;
    auto spike = synth(rate, 1.5, {{0.05, 0, {}}}, 0.04, 5);
    auto empty = run({Demod::NFM, 156825000, 16000}, rate, spike, nullptr, 0, 0, shift);
    require(!has(empty.status, "SQ:1"), "DC spike opened the squelch (level " + std::to_string(empty.noise) + ")");
    const Signal voice{0.3, -shift, [](double t) { return 3000 * std::sin(tau * 1000 * t); }};
    auto heard = run({Demod::NFM, 156800000, 16000}, rate, synth(rate, 1.5, {{0.05, 0, {}}, voice}, 0.04, 6),
                     nullptr, 0, 0, shift);
    require(has(heard.status, "SQ:1") && tone(heard.pcm, 1000) > 0.12, "carrier at the shifted dial not heard");
    std::cout << "DC spike, 60 kHz offset tuning: empty level " << empty.noise << ", carrier level " << heard.noise << '\n';
}

struct Tapped {
    std::vector<int16_t> pcm;
    std::vector<int64_t> ticks;
    std::vector<uint32_t> sequences;
    size_t audio = 0;
};
Tapped tapped(Tuning t, int rate, const std::vector<IQ>& iq, DataTap tap, size_t gap_at = 0) {
    Tapped out;
    ListenOptions o;
    o.tap = tap;
    o.data = [&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
        out.sequences.push_back(seq);
        out.ticks.push_back(tick);
        out.pcm.insert(out.pcm.end(), pcm.begin(), pcm.end());
        return true;
    };
    ListenDemod demod(t, [&](uint32_t, int64_t, std::span<const int16_t> pcm) { out.audio += pcm.size(); return true; },
                      std::move(o));
    const size_t block = size_t(rate / 50);
    uint32_t seq = 0;
    for (size_t i = 0; i < iq.size(); i += block, ++seq) {
        if (gap_at && i >= gap_at && i < gap_at + block) ++seq;
        demod.push(seq, rate, 1000, std::span(iq).subspan(i, std::min(block, iq.size() - i)));
    }
    demod.finish();
    return out;
}

// Goertzel-style tone amplitude at an arbitrary sample rate.
double tone_at(const std::vector<int16_t>& pcm, double hz, int rate, double skip = 0.2) {
    double re = 0, im = 0;
    size_t n = 0;
    for (size_t i = size_t(skip * rate); i < pcm.size(); ++i, ++n) {
        re += pcm[i] * std::cos(tau * hz * double(i) / rate);
        im += pcm[i] * std::sin(tau * hz * double(i) / rate);
    }
    return n ? 2 * std::hypot(re, im) / n / 32768 : 0;
}

void data_tap() {
    // AFSK tones at equal 3 kHz deviation must come out level (no
    // de-emphasis twist), even though a 1 dB-CNR channel keeps the squelch shut.
    const Signal afsk{0.5, 0, [](double t) { return 1500 * std::sin(tau * 1200 * t) + 1500 * std::sin(tau * 2200 * t); }};
    for (int rate : {24000, 240000}) {
        const auto out = tapped({Demod::NFM, 144390000, 16000}, rate, synth(rate, 1.0, {afsk}, 0.01), DataTap::Flat12);
        const double low = tone_at(out.pcm, 1200, sample_rate), high = tone_at(out.pcm, 2200, sample_rate);
        require(std::abs(db(low, high)) < 1 && low > 0.1, "Flat12 twist " + std::to_string(db(low, high)) + " dB");
        require(std::abs(double(out.pcm.size()) - sample_rate) < 200, "Flat12 rate");
        std::cout << "Flat12 @" << rate << ": 1200/2200 Hz " << low << " / " << high << '\n';
    }
    const auto quiet = tapped({Demod::NFM, 144390000, 16000}, 48000, synth(48000, 1.0, {{0.01, 0, {}}}, 0.05), DataTap::Flat12);
    require(std::ranges::any_of(quiet.pcm, [](int16_t s) { return s != 0; }), "squelch gated the data tap");
    // Flat48: exactly 48 kHz, 48 kHz ticks, a GMSK-like 2.4 kHz deviation tone.
    const Signal gmsk{0.5, 0, [](double t) { return 2400 * std::sin(tau * 4800 * t); }};
    for (int rate : {48000, 62500, 240000}) {
        const auto out = tapped({Demod::NFM, 161975000, 16000}, rate, synth(rate, 1.0, {gmsk}, 0.01), DataTap::Flat48);
        require(std::abs(double(out.pcm.size()) - 48000) < 400, "Flat48 rate " + std::to_string(out.pcm.size()));
        require(out.ticks.front() == 4000, "Flat48 ticks must be 48 kHz");
        const double a = tone_at(out.pcm, 4800, 48000);
        require(std::abs(a - 0.24) < 0.03, "Flat48 scale " + std::to_string(a));
    }
    bool threw = false;
    try { tapped({Demod::NFM, 161975000, 16000}, 24000, synth(24000, 0.1, {gmsk}, 0.01), DataTap::Flat48); }
    catch (const std::invalid_argument&) { threw = true; }
    require(threw, "Flat48 accepted 24 kS/s");
    const auto gap = tapped({Demod::NFM, 144390000, 16000}, 48000, synth(48000, 1.0, {afsk}, 0.01), DataTap::Flat12, 24000);
    bool jump = false;
    for (size_t i = 1; i < gap.sequences.size(); ++i) jump |= gap.sequences[i] != gap.sequences[i - 1] + 1;
    require(jump, "a lost packet must start a new data segment");
}

void gaps() {
    const int rate = 48000;
    const Signal s{0.5, 0, [](double t) { return 3000 * std::sin(tau * 1000 * t); }};
    auto out = run({Demod::NFM, 145500000, 16000}, rate, synth(rate, 1.0, {s}, 0.01), nullptr, 0, rate / 2);
    bool jump = false;
    for (size_t i = 1; i < out.sequences.size(); ++i) jump |= out.sequences[i] != out.sequences[i - 1] + 1;
    require(jump, "a lost IQ packet must start a new audio segment");
    bool threw = false;
    try { run({Demod::WFM, 98000000, 200000}, 48000, synth(48000, 0.1, {s}, 0.01)); }
    catch (const std::invalid_argument&) { threw = true; }
    require(threw, "WFM accepted a 48 kHz stream");
}

// The PS shows the RDS characters that match ASCII as themselves; the three
// that differ ($ is the currency sign) and bytes above 0x7D stay escaped.
void rds_characters() {
    using namespace fm_signal;
    require(ps_group("ZERODXFM", 0) == ze && ps_group("ZERODXFM", 2) == dx, "RDS block encoder disagrees with NRSC-4-A (0A groups)");
    const std::string_view name = "BEN & [$";
    std::vector<Group> groups;
    for (int segment = 0; segment < 4; ++segment) groups.push_back(ps_group(name, segment));
    const auto out = run({Demod::WFM, 98000000, 200000}, 250000, broadcast(250000, 3, groups));
    require(has(out.status, "PI:6A42 PS:BEN & [\\x24"), "RDS punctuation escaped or currency sign shown as $");
}

void wfm() {
    for (int rate : {250000, 312500, 1024000}) {
        const auto out = run({Demod::WFM, 98000000, 200000}, rate, fm_signal::broadcast(rate, 3));
        require(has(out.status, "PI:6A42 PS:ZERODXFM"), "RDS station name not reported at " + std::to_string(rate));
        const double a = tone(out.pcm, 1000), stereo = tone(out.pcm, 9000 - 0);
        require(a > 0.05 && db(a, tone(out.pcm, 3000)) > 20, "WFM 1 kHz audio missing at " + std::to_string(rate));
        (void)stereo;
        std::cout << "WFM @" << rate << ": 1 kHz " << a << ", " << out.status.back() << '\n';
    }
}

void tuning_rules() {
    require(demods_at(7100000) == std::vector{Demod::AM, Demod::USB, Demod::LSB, Demod::SAM, Demod::SAMU, Demod::SAML},
            "HF modes");
    require(demods_at(27185000) == std::vector{Demod::AM, Demod::USB, Demod::LSB, Demod::SAM, Demod::SAMU, Demod::SAML,
                                              Demod::NFM}, "CB modes");
    require(demods_at(98000000) == std::vector{Demod::NFM, Demod::WFM}, "FM broadcast modes");
    require(demods_at(121500000) == std::vector{Demod::AM}, "airband modes");
    require(demods_at(446006250) == std::vector{Demod::NFM}, "UHF modes");
    require(demods_at(50000) .empty() && demods_at(1100000000).empty(), "out of range");
    require(!Tuning{Demod::WFM, 120000000, 200000}.valid() && !Tuning{Demod::NFM, 156800000, 4000}.valid() &&
            Tuning{Demod::NFM, 156800000, 16000}.valid(), "tuning validity");
    require(default_cut(Demod::NFM) == 16000 && default_cut(Demod::WFM) == 200000, "FM default filters");
    require((Tuning{Demod::NFM, 156800000, 16000}.passband() == std::pair{156792000, 156808000}), "NFM passband");
}
}

int main() try {
    tuning_rules();
    nfm_audio();
    adjacent_channel();
    squelch();
    gaps();
    rds_characters();
    dc_spike();
    data_tap();
    wfm();
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
