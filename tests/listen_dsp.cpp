#include "core/listen.hpp"
#include "core/iq.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace zdx;

namespace {
constexpr double pi = std::numbers::pi;

void check(bool condition, const char* what) {
    if (!condition) throw std::runtime_error(what);
}

struct Capture {
    std::vector<int16_t> pcm;
    std::vector<uint32_t> seq;
    std::vector<int64_t> tick;
};

Capture run(Tuning tuning, double rate, std::span<const IQ> iq,
            size_t chunk = 4096, int64_t first_tick = 0) {
    Capture out;
    ListenDemod demod(tuning, [&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
        if (seq != out.seq.size()) throw std::runtime_error("non-contiguous output sequence");
        if (tick != first_tick + static_cast<int64_t>(out.pcm.size()))
            throw std::runtime_error("output tick drifted");
        out.seq.push_back(seq);
        out.tick.push_back(tick);
        out.pcm.insert(out.pcm.end(), pcm.begin(), pcm.end());
        return true;
    });
    uint32_t seq = 0;
    for (size_t i = 0; i < iq.size(); i += chunk) {
        size_t n = std::min(chunk, iq.size() - i);
        demod.push(seq++, rate, first_tick + static_cast<int64_t>(i), iq.subspan(i, n));
    }
    demod.finish();
    return out;
}

std::vector<IQ> analytic(double rate, double seconds,
                         std::initializer_list<std::pair<double, double>> parts) {
    size_t n = static_cast<size_t>(std::llround(rate * seconds));
    std::vector<IQ> out(n);
    for (size_t i = 0; i < n; ++i) {
        double t = i / rate;
        IQ z{};
        for (auto [hz, amp] : parts) {
            double phase = 2 * pi * hz * t;
            z += IQ(static_cast<float>(amp * std::cos(phase)),
                    static_cast<float>(amp * std::sin(phase)));
        }
        out[i] = z;
    }
    return out;
}

std::vector<IQ> am(double rate, double seconds, double carrier, double mod_hz,
                   double index, double carrier_phase = 0.4) {
    size_t n = static_cast<size_t>(std::llround(rate * seconds));
    std::vector<IQ> out(n);
    IQ rotation(static_cast<float>(std::cos(carrier_phase)),
                static_cast<float>(std::sin(carrier_phase)));
    for (size_t i = 0; i < n; ++i) {
        double envelope = carrier * (1 + index * std::cos(2 * pi * mod_hz * i / rate));
        out[i] = rotation * static_cast<float>(envelope);
    }
    return out;
}

double rms(const std::vector<int16_t>& pcm, size_t begin, size_t end) {
    check(begin < end && end <= pcm.size(), "invalid RMS window");
    double sum = 0;
    for (size_t i = begin; i < end; ++i) {
        double v = pcm[i];
        sum += v * v;
    }
    return std::sqrt(sum / static_cast<double>(end - begin));
}

double rms(const std::vector<int16_t>& pcm) {
    if (pcm.size() < 400) return 0;
    return rms(pcm, 200, pcm.size() - 100);
}

// Hann-windowed correlation amplitude at an audio frequency.
double tone(const std::vector<int16_t>& pcm, double hz, size_t begin = 200, size_t tail = 100) {
    if (pcm.size() <= begin + tail + 100) return 0;
    size_t end = pcm.size() - tail;
    size_t n = end - begin;
    double re = 0, im = 0, weight = 0;
    for (size_t k = 0; k < n; ++k) {
        double w = 0.5 - 0.5 * std::cos(2 * pi * k / (n - 1));
        double phase = 2 * pi * hz * static_cast<double>(begin + k) / sample_rate;
        double v = pcm[begin + k] * w;
        re += v * std::cos(phase);
        im += v * std::sin(phase);
        weight += w;
    }
    return 2 * std::hypot(re, im) / weight;
}

double correlation(const std::vector<int16_t>& a, const std::vector<int16_t>& b,
                   size_t begin = 1000, size_t tail = 200) {
    check(a.size() == b.size() && a.size() > begin + tail + 100, "correlation size");
    size_t end = a.size() - tail;
    double ab = 0, aa = 0, bb = 0;
    for (size_t i = begin; i < end; ++i) {
        ab += double(a[i]) * b[i];
        aa += double(a[i]) * a[i];
        bb += double(b[i]) * b[i];
    }
    return ab / std::sqrt(std::max(1e-12, aa * bb));
}

int max_abs(const std::vector<int16_t>& pcm, size_t begin = 0, size_t end = SIZE_MAX) {
    end = std::min(end, pcm.size());
    int result = 0;
    for (size_t i = begin; i < end; ++i)
        result = std::max(result, std::abs(static_cast<int>(pcm[i])));
    return result;
}

double mean(const std::vector<int16_t>& pcm, size_t begin, size_t end) {
    check(begin < end && end <= pcm.size(), "invalid mean window");
    double sum = 0;
    for (size_t i = begin; i < end; ++i) sum += pcm[i];
    return sum / static_cast<double>(end - begin);
}

void test_sidebands() {
    for (double rate : {12000.0, 240000.0}) {
        Tuning usb{Demod::USB, 14074000, 2400};
        Tuning lsb{Demod::LSB, 14074000, 2400};
        auto upper = run(usb, rate, analytic(rate, 0.4, {{1000, 0.3}}));
        auto upper_wrong = run(lsb, rate, analytic(rate, 0.4, {{1000, 0.3}}));
        check(tone(upper.pcm, 1000) > 3000, "USB did not pass upper sideband");
        check(tone(upper_wrong.pcm, 1000) < 100 && rms(upper_wrong.pcm) < 150,
              "LSB leaked upper sideband");

        auto lower = run(lsb, rate, analytic(rate, 0.4, {{-1000, 0.3}}));
        auto lower_wrong = run(usb, rate, analytic(rate, 0.4, {{-1000, 0.3}}));
        check(tone(lower.pcm, 1000) > 3000, "LSB did not pass lower sideband");
        check(tone(lower_wrong.pcm, 1000) < 100 && rms(lower_wrong.pcm) < 150,
              "USB leaked lower sideband");
    }
}

void test_am_sidebands() {
    Tuning tuning{Demod::AM, 1000000, 4000};
    for (double rate : {12000.0, 240000.0}) {
        auto dsb = run(tuning, rate, am(rate, 0.4, 0.6, 1000, 0.5));
        check(tone(dsb.pcm, 1000) > 3000, "AM did not demodulate both sidebands");
        check(std::abs(mean(dsb.pcm, 1500, dsb.pcm.size() - 500)) < 100,
              "AM carrier DC not removed");

        auto upper_only = run(tuning, rate, analytic(rate, 0.4, {{0, 0.6}, {1000, 0.15}}));
        auto lower_only = run(tuning, rate, analytic(rate, 0.4, {{0, 0.6}, {-1000, 0.15}}));
        double a = tone(upper_only.pcm, 1000);
        double b = tone(lower_only.pcm, 1000);
        check(a > 2500 && b > 2500, "AM channel filter dropped one sideband");
        check(std::max(a, b) / std::min(a, b) < 1.1, "AM sidebands asymmetric");
    }
}

void test_adjacent_interferer() {
    Tuning usb{Demod::USB, 14074000, 2400};
    Tuning lsb{Demod::LSB, 14074000, 2400};
    for (double rate : {12000.0, 240000.0}) {
        auto wanted = run(usb, rate, analytic(rate, 0.5, {{1000, 0.2}}));
        auto adjacent = run(usb, rate, analytic(rate, 0.5, {{1000, 0.2}, {5000, 2.0}}));
        auto image = run(usb, rate, analytic(rate, 0.5, {{1000, 0.2}, {-1000, 2.0}}));
        check(correlation(wanted.pcm, adjacent.pcm) > 0.99, "adjacent channel leaked into USB");
        check(correlation(wanted.pcm, image.pcm) > 0.99, "opposite sideband leaked into USB");

        auto adjacent_only = run(usb, rate, analytic(rate, 0.4, {{5000, 2.0}}));
        auto image_only = run(usb, rate, analytic(rate, 0.4, {{-1000, 2.0}}));
        check(rms(adjacent_only.pcm) < 150, "adjacent interferer not rejected");
        check(rms(image_only.pcm) < 150, "opposite sideband not rejected");
        auto lsb_image = run(lsb, rate, analytic(rate, 0.4, {{1000, 2.0}}));
        check(rms(lsb_image.pcm) < 150, "LSB leaked opposite sideband");
    }
}

void test_bandwidth() {
    Tuning narrow{Demod::USB, 7000000, 2000};
    Tuning wide{Demod::USB, 7000000, 3000};
    auto pass_narrow = run(narrow, 12000, analytic(12000, 0.4, {{1500, 0.3}}));
    auto pass_wide = run(wide, 12000, analytic(12000, 0.4, {{1500, 0.3}}));
    check(tone(pass_narrow.pcm, 1500) > 3000 && tone(pass_wide.pcm, 1500) > 3000,
          "USB mid passband rejected");

    auto edge_wide = run(wide, 12000, analytic(12000, 0.4, {{2400, 0.3}}));
    auto edge_narrow = run(narrow, 12000, analytic(12000, 0.4, {{2400, 0.3}}));
    check(tone(edge_wide.pcm, 2400) > 3000, "wide USB cut rejected in-band tone");
    check(tone(edge_narrow.pcm, 2400) < 200 && rms(edge_narrow.pcm) < 200,
          "narrow USB cut passed 2400 Hz");

    auto high = run(wide, 12000, analytic(12000, 0.4, {{3400, 0.3}}));
    check(tone(high.pcm, 3400) < 200 && rms(high.pcm) < 200, "USB high cut leaked 3400 Hz");
    auto low = run(wide, 12000, analytic(12000, 0.4, {{100, 0.3}}));
    check(tone(low.pcm, 100) < 1800 && rms(low.pcm) < 1800, "USB low cut leaked 100 Hz");
    auto low_pass = run(wide, 12000, analytic(12000, 0.4, {{400, 0.3}}));
    check(tone(low_pass.pcm, 400) > 3000, "USB low passband rejected");

    Tuning lsb_narrow{Demod::LSB, 7000000, 2000};
    Tuning lsb_wide{Demod::LSB, 7000000, 3000};
    auto lsb_edge = run(lsb_wide, 12000, analytic(12000, 0.4, {{-2400, 0.3}}));
    auto lsb_reject = run(lsb_narrow, 12000, analytic(12000, 0.4, {{-2400, 0.3}}));
    check(tone(lsb_edge.pcm, 2400) > 3000, "wide LSB cut rejected in-band tone");
    check(tone(lsb_reject.pcm, 2400) < 200, "narrow LSB cut passed 2400 Hz");

    Tuning am_narrow{Demod::AM, 1000000, 2500};
    Tuning am_wide{Demod::AM, 1000000, 4000};
    auto am_pass = run(am_wide, 12000, am(12000, 0.4, 0.6, 1000, 0.4));
    check(tone(am_pass.pcm, 1000) > 3000, "AM mid passband rejected");
    auto am_edge = run(am_wide, 12000,
                       analytic(12000, 0.4, {{0, 0.6}, {3000, 0.15}, {-3000, 0.15}}));
    auto am_edge_narrow = run(am_narrow, 12000,
                              analytic(12000, 0.4, {{0, 0.6}, {3000, 0.15}, {-3000, 0.15}}));
    check(tone(am_edge.pcm, 3000) > 2500, "wide AM cut rejected in-band sideband");
    check(tone(am_edge_narrow.pcm, 3000) < 200, "narrow AM cut passed 3000 Hz sideband");
    auto am_high = run(am_wide, 12000,
                       analytic(12000, 0.4, {{0, 0.6}, {4500, 0.15}, {-4500, 0.15}}));
    check(tone(am_high.pcm, 4500) < 200, "AM high cut leaked 4500 Hz");
}

void test_fading_and_agc() {
    // AM fading across a 9:1 carrier swing stays audible, even, and unclipped.
    {
        double rate = 240000, seconds = 2.0;
        size_t n = static_cast<size_t>(rate * seconds);
        std::vector<IQ> signal(n);
        for (size_t i = 0; i < n; ++i) {
            double t = i / rate;
            double fade = 0.15 + 0.12 * std::cos(2 * pi * 0.5 * t);
            double envelope = fade * (0.7 + 0.3 * std::cos(2 * pi * 1000 * t));
            signal[i] = IQ(static_cast<float>(envelope), 0);
        }
        auto out = run({Demod::AM, 1000000, 4000}, rate, signal);
        check(max_abs(out.pcm) < 32000 && max_abs(out.pcm) > 2000, "AM fading clipped or silent");
        double lo = 1e9, hi = 0;
        for (int k = 0; k < 4; ++k) {
            size_t a = k * out.pcm.size() / 4 + 1200;
            size_t b = (k + 1) * out.pcm.size() / 4 - 100;
            double level = rms(out.pcm, a, b);
            lo = std::min(lo, level);
            hi = std::max(hi, level);
        }
        check(lo > 2000 && hi / lo < 1.5, "AM AGC did not track fading");
    }

    // SSB weak carrier boosted, strong signal bounded below clipping.
    {
        Tuning usb{Demod::USB, 14074000, 2400};
        auto weak = run(usb, 12000, analytic(12000, 0.5, {{1000, 0.002}}));
        check(rms(weak.pcm) > 1000 && max_abs(weak.pcm) < 32000, "weak SSB not boosted safely");
        auto tiny = run(usb, 12000, analytic(12000, 0.5, {{1000, 0.00001}}));
        check(max_abs(tiny.pcm) < 500, "AGC gain not bounded for tiny input");
        auto strong = run(usb, 12000, analytic(12000, 0.5, {{1000, 5.0}}));
        check(max_abs(strong.pcm) < 32000 && rms(strong.pcm) > 2000, "strong SSB clipped");
    }

    // SSB fading from strong to weak is smoothed by the AGC.
    {
        double rate = 12000, seconds = 2.0;
        size_t n = static_cast<size_t>(rate * seconds);
        std::vector<IQ> signal(n);
        for (size_t i = 0; i < n; ++i) {
            double t = i / rate;
            double amp = 0.05 + 0.045 * std::cos(2 * pi * 0.5 * t);
            double phase = 2 * pi * 1000 * t;
            signal[i] = IQ(static_cast<float>(amp * std::cos(phase)),
                           static_cast<float>(amp * std::sin(phase)));
        }
        auto out = run({Demod::USB, 7000000, 2400}, rate, signal);
        check(max_abs(out.pcm) < 32000, "SSB fading clipped");
        size_t third = out.pcm.size() / 3;
        double a = rms(out.pcm, 1500, third - 100);
        double b = rms(out.pcm, 2 * third + 1500, out.pcm.size() - 100);
        check(a > 2000 && b > 2000 && std::max(a, b) / std::min(a, b) < 1.6,
              "SSB AGC did not track fading");
    }
}

// Deterministic complex noise, roughly Gaussian (sum of four uniforms).
std::vector<IQ> noise(size_t n, double amplitude, uint32_t seed = 7) {
    std::vector<IQ> out(n);
    auto uniform = [&] { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / double(1u << 24) - 0.5; };
    for (auto& z : out) {
        double re = 0, im = 0;
        for (int k = 0; k < 4; ++k) { re += uniform(); im += uniform(); }
        z = IQ(static_cast<float>(amplitude * re), static_cast<float>(amplitude * im));
    }
    return out;
}

void test_agc_pauses_and_dynamics() {
    constexpr double rate = 12000;
    // SSB: speech, then a pause of noise 30 dB below it. The hang AGC keeps
    // the speech gain through the pause instead of lifting the noise to speech
    // volume, and recovers its gain once the silence outlasts the hang.
    {
        auto signal = analytic(rate, 1.0, {{1000, 0.1}});
        auto quiet = noise(size_t(rate * 5.0), 0.003);
        signal.insert(signal.end(), quiet.begin(), quiet.end());
        auto out = run({Demod::USB, 7000000, 2400}, rate, signal);
        const double speech = rms(out.pcm, 3600, 12000);
        const double pause = rms(out.pcm, 13800, 21600);
        const double later = rms(out.pcm, 60000, 69600);
        check(speech > 2000, "SSB speech too quiet");
        check(pause < 0.1 * speech, "SSB AGC lifted the pause to speech level");
        check(later > 5 * pause, "SSB AGC did not recover after a long silence");
    }
    // AM: loud and quiet programme on a steady carrier keep their difference
    // (index 0.8 against 0.2 is 12 dB).
    {
        size_t n = size_t(rate * 2.0);
        std::vector<IQ> signal(n);
        for (size_t i = 0; i < n; ++i) {
            const double index = i < n / 2 ? 0.8 : 0.2;
            signal[i] = IQ(static_cast<float>(0.3 * (1 + index * std::cos(2 * pi * 1000 * i / rate))), 0);
        }
        auto out = run({Demod::AM, 6070000, 4000}, rate, signal);
        const double loud = rms(out.pcm, 3600, 12000), quiet = rms(out.pcm, 15600, 24000);
        check(quiet > 1000 && loud / quiet > 3, "AM AGC flattened programme dynamics");
    }
}

Capture run_status(Tuning tuning, std::span<const IQ> iq, std::vector<std::string>& status) {
    Capture out;
    ListenOptions options;
    options.status = [&](std::string_view s) { status.emplace_back(s); };
    ListenDemod demod(tuning, [&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
        out.seq.push_back(seq);
        out.tick.push_back(tick);
        out.pcm.insert(out.pcm.end(), pcm.begin(), pcm.end());
        return true;
    }, options);
    uint32_t seq = 0;
    for (size_t i = 0; i < iq.size(); i += 4096)
        demod.push(seq++, 12000, int64_t(i), iq.subspan(i, std::min<size_t>(4096, iq.size() - i)));
    demod.finish();
    return out;
}

void test_synchronous_am() {
    constexpr double rate = 12000;
    // Selective fading: the carrier 12 dB below each sideband, 20 Hz off the
    // dial. The envelope detector folds the 1 kHz tone into a strong 2 kHz
    // harmonic; synchronous AM locks and stays clean.
    const auto faded = analytic(rate, 2.0, {{20, 0.05}, {1020, 0.2}, {-980, 0.2}});
    std::vector<std::string> status;
    auto sam = run_status({Demod::SAM, 6070000, 4000}, faded, status);
    auto envelope = run({Demod::AM, 6070000, 4000}, rate, faded);
    const size_t begin = sam.pcm.size() / 2;
    const double sam_distortion = tone(sam.pcm, 2000, begin) / tone(sam.pcm, 1000, begin);
    const double am_distortion = tone(envelope.pcm, 2000, begin) / tone(envelope.pcm, 1000, begin);
    check(!status.empty() && status.back() == "LK:1", "SAM did not lock to a faded carrier");
    check(tone(sam.pcm, 1000, begin) > 2000, "SAM audio too quiet");
    check(sam_distortion < 0.05, "SAM distorted under selective fading");
    check(am_distortion > 0.2, "fading test does not distort the envelope detector");

    // Ordinary AM, 40 Hz off the dial: SAM plays it like the envelope detector.
    const auto normal = am(rate, 2.0, 0.3, 1000, 0.5);
    std::vector<IQ> shifted(normal.size());
    for (size_t i = 0; i < normal.size(); ++i)
        shifted[i] = normal[i] * std::polar(1.0f, static_cast<float>(2 * pi * 40 * i / rate));
    status.clear();
    auto locked = run_status({Demod::SAM, 6070000, 4000}, shifted, status);
    auto plain = run({Demod::AM, 6070000, 4000}, rate, shifted);
    const double ratio = tone(locked.pcm, 1000, begin) / tone(plain.pcm, 1000, begin);
    check(!status.empty() && status.back() == "LK:1", "SAM did not lock 40 Hz off the dial");
    check(ratio > 0.8 && ratio < 1.25, "SAM level differs from AM on an ordinary signal");

    // SAM-U and SAM-L: an AM station (1 kHz tone, carrier 10 Hz off the dial)
    // with an interfering tone 2.5 kHz below or above the carrier. One
    // sideband keeps the station and rejects the interferer on the other side;
    // SAM with both sidebands keeps both (the control).
    for (const bool upper : {true, false}) {
        const double interferer = upper ? -2500 : 2500;
        const auto mixed = analytic(rate, 2.0, {{10, 0.3}, {1010, 0.075}, {-990, 0.075}, {10 + interferer, 0.06}});
        status.clear();
        auto one = run_status({upper ? Demod::SAMU : Demod::SAML, 6070000, 4000}, mixed, status);
        auto both = run({Demod::SAM, 6070000, 4000}, rate, mixed);
        check(!status.empty() && status.back() == "LK:1", "SAM-U/L did not lock");
        const double wanted = tone(one.pcm, 1000, begin), rejected = tone(one.pcm, 2500, begin);
        // In SAM the one-sided interferer plays at about 0.4 of the two-sided tone.
        check(tone(both.pcm, 2500, begin) > 0.25 * tone(both.pcm, 1000, begin), "the interferer is too weak to test rejection");
        check(rejected < 0.05 * wanted, upper ? "SAM-U did not reject a lower-side interferer" : "SAM-L did not reject an upper-side interferer");
        const double level = wanted / tone(both.pcm, 1000, begin);
        check(level > 0.8 && level < 1.25, "SAM-U/L level differs from SAM");
    }

    // Noise alone never reports a lock.
    status.clear();
    run_status({Demod::SAM, 6070000, 4000}, noise(size_t(rate * 2.0), 0.05), status);
    check(std::ranges::find(status, "LK:1") == status.end(), "SAM locked to noise");
}

void test_gap_and_reset() {
    Tuning usb{Demod::USB, 14074000, 2400};
    auto signal = analytic(12000, 0.2, {{1000, 0.3}});
    std::vector<IQ> zeros(2048, IQ{});
    Capture out;
    ListenDemod demod(usb, [&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
        out.seq.push_back(seq);
        out.tick.push_back(tick);
        out.pcm.insert(out.pcm.end(), pcm.begin(), pcm.end());
        return true;
    });
    demod.push(42, 12000, 0, signal);
    size_t before = out.pcm.size();
    uint32_t last_seq = out.seq.back();
    check(before > 1000 && out.tick.front() == 0, "initial stream output");

    // Sequence gap and clock jump reset filter, demodulator and AGC state.
    demod.push(44, 12000, 180000, zeros);
    check(out.seq.back() > last_seq + 1, "gap did not skip output sequence");
    size_t gap_start = before;
    check(out.tick.back() == 180000, "gap did not reset tick");
    check(max_abs(out.pcm, gap_start, out.pcm.size()) == 0, "gap retained previous filter state");
    size_t after_gap = out.pcm.size();
    demod.finish();
    check(out.pcm.size() == after_gap + 120, "finish tail length");
    check(max_abs(out.pcm, after_gap, out.pcm.size()) == 0, "finish tail retained stale state");

    // A rate change likewise starts a clean stream at the new tick.
    Capture rate_out;
    ListenDemod resampled(usb, [&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
        rate_out.seq.push_back(seq);
        rate_out.tick.push_back(tick);
        rate_out.pcm.insert(rate_out.pcm.end(), pcm.begin(), pcm.end());
        return true;
    });
    resampled.push(0, 12000, 0, signal);
    size_t marker = rate_out.pcm.size();
    uint32_t seq_before = rate_out.seq.back();
    size_t callback_before = rate_out.tick.size();
    resampled.push(1, 24000, 500000, std::vector<IQ>(4800, IQ{}));
    resampled.finish();
    check(rate_out.seq.back() > seq_before + 1, "rate change did not skip sequence");
    check(rate_out.tick[callback_before] == 500000, "rate change did not reset tick");
    check(max_abs(rate_out.pcm, marker, rate_out.pcm.size()) == 0,
          "rate change retained stale state");
}

void test_cancellation() {
    for (double rate : {12000.0, 240000.0}) {
        std::vector<IQ> data(4096 * 4, IQ(0.2f, 0));
        int calls = 0;
        int64_t expected_tick = 0;
        size_t produced = 0;
        ListenDemod demod({Demod::USB, 7000000, 2400},
                          [&](uint32_t seq, int64_t tick, std::span<const int16_t> pcm) {
            check(seq == static_cast<uint32_t>(calls), "cancel sequence");
            check(tick == expected_tick, "cancel tick");
            expected_tick += static_cast<int64_t>(pcm.size());
            produced += pcm.size();
            return ++calls < 2;
        });
        bool continued = demod.push(0, rate, 0, data);
        check(!continued, "sink cancellation not propagated");
        check(calls == 2 && produced > 0, "cancellation did not stop processing");
    }
}

void test_duration_and_splits() {
    auto full=analytic(3072000,0.2,{{1000,0.3}});
    check(run({Demod::USB,7000000,2400},3072000,full).pcm.size()==2400,
          "lost SRC tail at exact 4096-sample boundary");
    for (double rate : {10000.0, 12000.0, 19200.0, 48000.0, 240000.0, 1024000.0, 3072000.0}) {
        auto signal = analytic(rate, 0.25, {{1000, 0.3}});
        auto out = run({Demod::USB, 7000000, 2400}, rate, signal, 4096, 72000);
        check(out.pcm.size() == 3000, "incorrect resampled duration");
        check(!out.tick.empty() && out.tick.front() == 72000, "incorrect first tick");
    }

    for (double rate : {12000.0, 240000.0}) {
        auto signal = analytic(rate, 0.25, {{1000, 0.3}});
        auto baseline = run({Demod::USB, 7000000, 2400}, rate, signal, 16384, 500);
        for (size_t chunk : {32u, 337u, 513u, 1024u, 4096u}) {
            auto split = run({Demod::USB, 7000000, 2400}, rate, signal, chunk, 500);
            check(split.pcm == baseline.pcm, "packet splitting changed audio");
            check(split.tick.front() == 500, "split run shifted first tick");
            for (size_t i = 1; i < split.tick.size(); ++i)
                check(split.tick[i] > split.tick[i - 1], "split tick not increasing");
        }
    }
}

void test_validation() {
    using Sink = UsbDemod::Sink;
    Sink sink = [](uint32_t, int64_t, std::span<const int16_t>) { return true; };
    auto rejects = [&](Tuning t) {
        try {
            ListenDemod demod(t, sink);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    check(rejects({Demod::AM, 99999, 4000}), "dial below range accepted");
    check(rejects({Demod::AM, 30000001, 4000}), "dial above range accepted");
    check(rejects({Demod::AM, 1000000, 3000}), "invalid AM cut accepted");
    check(rejects({Demod::USB, 7000000, 4000}), "invalid USB cut accepted");
    check(rejects({Demod::LSB, 7000000, 2500}), "invalid LSB cut accepted");
    check(!rejects({Demod::AM, 100000, 2500}), "valid low dial rejected");
    check(!rejects({Demod::USB, 30000000, 3000}), "valid high dial rejected");
    check(!rejects({Demod::LSB, 7000000, 2000}), "valid LSB cut rejected");

    ListenDemod demod({Demod::AM, 1000000, 4000}, sink);
    for (double bad : {9999.0, 3072001.0, std::nan("")}) {
        bool threw = false;
        try {
            demod.push(0, bad, 0, {});
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "invalid IQ rate accepted");
    }
}
} // namespace

int main() {
    try {
        test_sidebands();
        test_am_sidebands();
        test_adjacent_interferer();
        test_bandwidth();
        test_fading_and_agc();
        test_agc_pauses_and_dynamics();
        test_synchronous_am();
        test_gap_and_reset();
        test_cancellation();
        test_duration_and_splits();
        test_validation();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "listen_dsp: %s\n", error.what());
        return 1;
    }
    return 0;
}
