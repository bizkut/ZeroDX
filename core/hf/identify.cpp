// V ID for the data modes: measure the signal at the cursor, then confirm with
// the Radio Lab decoder itself. A mode is named only when the decoder accepts
// the audio (checked characters, FEC, an image with sync); measurements alone
// give a description, never a mode.
#include "core/hf/identify.hpp"
#include "core/hf/hf.hpp"
#include <fft/kiss_fft.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <numeric>
#include <vector>

namespace zdx::hf {
namespace {
constexpr int rate = 12000;
constexpr int fft_size = 4096; // 2.93 Hz bins
constexpr double bin_hz = double(rate) / fft_size;
constexpr double pi = std::numbers::pi;

// Average power spectrum of the window, 50% overlapped Hann frames.
std::vector<double> spectrum(std::span<const int16_t> pcm) {
    std::vector<double> power(fft_size / 2, 0.0);
    std::unique_ptr<std::remove_pointer_t<kiss_fft_cfg>, decltype(&kiss_fft_free)> plan(
        kiss_fft_alloc(fft_size, 0, nullptr, nullptr), kiss_fft_free);
    std::vector<kiss_fft_cpx> in(fft_size), out(fft_size);
    int frames = 0;
    for (size_t at = 0; at + fft_size <= pcm.size(); at += fft_size / 2, ++frames) {
        for (int i = 0; i < fft_size; ++i)
            in[i] = {float(pcm[at + i] * (0.5 - 0.5 * std::cos(2 * pi * i / fft_size))), 0.f};
        kiss_fft(plan.get(), in.data(), out.data());
        for (int k = 0; k < fft_size / 2; ++k) power[k] += out[k].r * out[k].r + out[k].i * out[k].i;
    }
    if (frames) for (auto& p : power) p /= frames;
    return power;
}

int bin(double hz) { return std::clamp(int(std::lround(hz / bin_hz)), 0, fft_size / 2 - 1); }
double db(double x) { return 10 * std::log10(x + 1e-12); }

double peak_in(const std::vector<double>& p, double lo, double hi, double* at = nullptr) {
    double best = 0;
    for (int k = bin(lo); k <= bin(hi); ++k)
        if (p[k] > best) { best = p[k]; if (at) *at = k * bin_hz; }
    return best;
}

double median_in(const std::vector<double>& p, double lo, double hi) {
    std::vector<double> v(p.begin() + bin(lo), p.begin() + bin(hi) + 1);
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

// Text a decoder produced: characters and the share that are letters, digits
// or spaces (noise decodes to scattered punctuation and figures).
// Control characters (CR, LF, NUL, DEL, BEL) are neither.
struct Text {
    std::string text;
    size_t clean() const {
        return size_t(std::ranges::count_if(text, [](unsigned char c) { return std::isalnum(c) || c == ' '; }));
    }
    size_t printable() const {
        return size_t(std::ranges::count_if(text, [](unsigned char c) { return c >= 32 && c < 127; }));
    }
    bool convincing(size_t minimum) const { return printable() >= minimum && clean() >= printable() * 4 / 5; }
};

struct Outcome {
    Text text;
    std::vector<Report> reports;
    std::vector<std::string> statuses;
    int image_rows = 0;
    std::string image_mode;
};

Outcome run(Config config, std::span<const int16_t> pcm, int64_t tick) {
    Outcome out;
    Sink sink;
    sink.text = [&](int64_t, std::string_view t) { out.text.text.append(t); };
    sink.report = [&](Report r) { out.reports.push_back(std::move(r)); };
    sink.status = [&](std::string_view s) { out.statuses.emplace_back(s); };
    sink.image = [&](const Image& image) {
        if (image.rows > out.image_rows) { out.image_rows = image.rows; out.image_mode = image.mode; }
    };
    auto decoder = make(config, sink);
    for (size_t at = 0; at < pcm.size(); at += 1200)
        decoder->push(tick + int64_t(at), pcm.subspan(at, std::min<size_t>(1200, pcm.size() - at)));
    decoder->finish();
    return out;
}

std::string trimmed(std::string_view text) {
    std::string out;
    for (char c : text) if (c != '\r' && c != '\n') out += c; else if (!out.empty() && out.back() != ' ') out += ' ';
    if (out.size() > 60) out = out.substr(out.size() - 60);
    return out;
}

// Keying rate of a two-tone signal: each tone's envelope through a moving
// average one cycle of the shift long (which nulls the other tone), the
// difference sliced with hysteresis, and the shortest common run between
// transitions taken as one bit.
double fsk_baud(std::span<const int16_t> pcm, double low, double high) {
    const int length = std::max(8, int(std::lround(rate / (high - low))));
    std::vector<std::complex<double>> a(length), b(length);
    std::complex<double> sa, sb;
    std::vector<float> diff;
    diff.reserve(pcm.size());
    for (size_t n = 0; n < pcm.size(); ++n) {
        const double x = pcm[n];
        const auto va = x * std::polar(1.0, -2 * pi * high * double(n) / rate);
        const auto vb = x * std::polar(1.0, -2 * pi * low * double(n) / rate);
        const size_t i = n % size_t(length);
        sa += va - a[i]; sb += vb - b[i]; a[i] = va; b[i] = vb;
        diff.push_back(float(std::norm(sa) - std::norm(sb)));
    }
    std::vector<float> magnitude(diff.size());
    std::transform(diff.begin(), diff.end(), magnitude.begin(), [](float v) { return std::abs(v); });
    std::nth_element(magnitude.begin(), magnitude.begin() + magnitude.size() / 2, magnitude.end());
    const float hysteresis = 0.3f * magnitude[magnitude.size() / 2];
    std::vector<double> runs;
    int state = 0;
    size_t last = 0;
    for (size_t n = 0; n < diff.size(); ++n) {
        const int now = diff[n] > hysteresis ? 1 : diff[n] < -hysteresis ? -1 : state;
        if (now != state) {
            if (state != 0 && n > last) runs.push_back(double(n - last));
            state = now;
            last = n;
        }
    }
    if (runs.size() < 20) return 0;
    std::ranges::sort(runs);
    // Ignore a few glitches below the shortest real run.
    const double unit = runs[runs.size() / 10];
    // Snap to the standard rates within 15%.
    for (double baud : {45.45, 50.0, 75.0, 100.0, 110.0, 150.0, 200.0, 300.0})
        if (std::abs(unit - rate / baud) <= 0.15 * rate / baud) return baud;
    return rate / unit;
}

// The two tones of an FSK signal: where its instantaneous frequency dwells.
// Spectral peaks of keyed FSK sit outside the tones (by about the keying
// rate), so they are not used for tuning. Returns false unless the dwell is
// clearly two-valued, each tone held at least `minimum` of the strong samples.
bool fsk_pass(std::span<const int16_t> pcm, double around, double minimum, double* low, double* high) {
    // Moving averages of 10 and 7 samples: pass +/-450 Hz around `around`,
    // suppress the mixing image (beyond 2 kHz) that would bias the reading.
    constexpr int smooth = 12;
    std::vector<std::complex<double>> ring(10), ring2(7);
    std::complex<double> acc, acc2, previous;
    std::vector<float> freq, level;
    freq.reserve(pcm.size());
    level.reserve(pcm.size());
    double fsum = 0;
    std::vector<double> fring(smooth);
    for (size_t n = 0; n < pcm.size(); ++n) {
        const auto v = double(pcm[n]) * std::polar(1.0, -2 * pi * around * double(n) / rate);
        acc += v - ring[n % 10]; ring[n % 10] = v;
        acc2 += acc - ring2[n % 7]; ring2[n % 7] = acc;
        const double f = std::arg(acc2 * std::conj(previous)) * rate / (2 * pi);
        previous = acc2;
        fsum += f - fring[n % smooth]; fring[n % smooth] = f;
        freq.push_back(float(around + fsum / smooth));
        level.push_back(float(std::norm(acc2)));
    }
    // Strong samples: within 7 dB of the 90th percentile. (A median would
    // split a clean signal by tone, as the filter passes one slightly weaker.)
    std::vector<float> sorted = level;
    const auto top = sorted.begin() + std::ptrdiff_t(sorted.size() * 9 / 10);
    std::nth_element(sorted.begin(), top, sorted.end());
    const float strong = 0.2f * *top;
    constexpr double step = 5, span = 500;
    std::vector<double> histogram(size_t(2 * span / step) + 1, 0.0);
    size_t used = 0;
    for (size_t n = 0; n < freq.size(); ++n) {
        if (level[n] < strong) continue;
        const double offset = freq[n] - around + span;
        if (offset < 0 || offset >= 2 * span) continue;
        histogram[size_t(offset / step)] += 1;
        ++used;
    }
    if (used < 2000) return false;
    std::vector<double> smoothed(histogram.size(), 0.0);
    for (size_t i = 2; i + 2 < histogram.size(); ++i)
        for (int k = -2; k <= 2; ++k) smoothed[i] += histogram[i + k];
    const auto first = size_t(std::max_element(smoothed.begin(), smoothed.end()) - smoothed.begin());
    size_t second = first;
    for (size_t i = 0; i < smoothed.size(); ++i)
        if (std::abs(double(i) - double(first)) * step >= 140 && (second == first || smoothed[i] > smoothed[second])) second = i;
    if (second == first) return false;
    // Each tone's share: dwell within 40 Hz of it.
    auto share = [&](size_t at) {
        double sum = 0;
        for (size_t i = at >= 8 ? at - 8 : 0; i <= std::min(histogram.size() - 1, at + 8); ++i) sum += histogram[i];
        return sum / double(used);
    };
    const size_t lo = std::min(first, second), hi = std::max(first, second);
    // A real dip between the tones (keyed, not swept).
    const double dip = *std::min_element(smoothed.begin() + std::ptrdiff_t(lo), smoothed.begin() + std::ptrdiff_t(hi));
    if (share(first) < minimum || share(second) < minimum || dip > 0.5 * std::min(smoothed[lo], smoothed[hi])) return false;
    *low = around - span + (double(lo) + 0.5) * step;
    *high = around - span + (double(hi) + 0.5) * step;
    return true;
}

// The first pass, centred on the strongest tone, only locates the pair (the
// other tone reads low there); the second, centred between them, needs each
// tone held at least 15% of the time.
bool fsk_tones(std::span<const int16_t> pcm, double around, double* low, double* high) {
    if (!fsk_pass(pcm, around, 0.04, low, high)) return false;
    return fsk_pass(pcm, (*low + *high) / 2, 0.15, low, high);
}

// Width of the band the signal occupies, in Hz: bins within 20 dB of the
// strongest between lo and hi.
double occupied(const std::vector<double>& p, double lo, double hi) {
    const double top = peak_in(p, lo, hi);
    int count = 0;
    for (int k = bin(lo); k <= bin(hi); ++k) count += db(p[k]) >= db(top) - 20;
    return count * bin_hz;
}

// WeatherFax keeps its 120 lines per minute through a whole chart: the FM
// deviation repeats every 0.5 s (6000 samples), far more than at other lags.
bool fax_rhythm(std::span<const int16_t> pcm, double* strength) {
    if (pcm.size() < size_t(8 * rate)) return false;
    // Instantaneous frequency around 1900 Hz from one-sample phase steps,
    // low-passed to 1.2 kHz with a short moving average.
    // Two moving averages (10 and 7 samples) remove the mixing image at
    // 3.4-4.2 kHz while passing +/-400 Hz.
    std::vector<float> dev;
    dev.reserve(pcm.size());
    std::complex<double> previous, acc, acc2;
    std::vector<std::complex<double>> ring(10), ring2(7);
    for (size_t n = 0; n < pcm.size(); ++n) {
        const auto v = double(pcm[n]) * std::polar(1.0, -2 * pi * 1900.0 * double(n) / rate);
        acc += v - ring[n % 10]; ring[n % 10] = v;
        acc2 += acc - ring2[n % 7]; ring2[n % 7] = acc;
        dev.push_back(float(std::arg(acc2 * std::conj(previous))));
        previous = acc2;
    }
    const double mean = std::accumulate(dev.begin(), dev.end(), 0.0) / double(dev.size());
    double energy = 0;
    for (auto& d : dev) { d -= float(mean); energy += double(d) * d; }
    if (energy <= 0) return false;
    auto correlation = [&](size_t lag) {
        double sum = 0;
        for (size_t n = lag; n < dev.size(); ++n) sum += double(dev[n]) * dev[n - lag];
        return sum / energy * double(dev.size()) / double(dev.size() - lag);
    };
    double best = 0;
    for (size_t lag = 5985; lag <= 6015; lag += 3) best = std::max(best, correlation(lag));
    const double off = std::max(correlation(4500), correlation(7500));
    *strength = best;
    return best >= 0.25 && best - off >= 0.15;
}
} // namespace

SignalId identify(std::span<const int16_t> pcm, int64_t tick, int cursor_hz) {
    auto id = identify_signal(pcm, tick, cursor_hz);
    if ((id.mode && *id.mode != Mode::CW && *id.mode != Mode::WSPR) ||
        id.reason == "Window too short" || id.reason == "Cursor outside audio band") return id;
    auto data = identify_data(pcm, tick, cursor_hz);
    if (data.mode) return data;
    if (!id.mode && (id.reason.starts_with("No signal") || id.reason == "Unrecognized modulation")) id.reason = data.reason;
    return id;
}

SignalId identify_data(std::span<const int16_t> pcm, int64_t tick, int cursor_hz) {
    SignalId id;
    if (pcm.size() < size_t(2 * rate)) { id.reason = "Window too short"; return id; }
    const auto power = spectrum(pcm);
    const double floor = median_in(power, 200, 3500);
    const double cursor = cursor_hz;
    char note[160];

    // Images first: their decoders need no tuning and lock only on real sync.
    if (cursor >= 1000 && cursor <= 2500) {
        if (const auto sstv = run({.kind = Kind::Sstv}, pcm, tick); sstv.image_rows >= 16) {
            id.mode = Mode::SSTV;
            id.reason = "SSTV " + sstv.image_mode + ": " + std::to_string(sstv.image_rows) + " lines in sync";
            return id;
        }
        if (const auto fax = run({.kind = Kind::Fax}, pcm, tick); fax.image_rows >= 8) {
            id.mode = Mode::Fax;
            id.reason = "WeatherFax: chart start and " + std::to_string(fax.image_rows) + " lines";
            return id;
        }
        double strength = 0;
        // Fax sweeps most of 1500-2300 Hz; narrow signals are never checked.
        if (occupied(power, 1300, 2500) >= 500 && fax_rhythm(pcm, &strength)) {
            id.mode = Mode::Fax;
            id.period = 0.5f;
            std::snprintf(note, sizeof note, "WeatherFax: 120 lines/min (%.2f); waits for the next chart", strength);
            id.reason = note;
            return id;
        }
    }

    double p1_hz = 0;
    const double p1 = peak_in(power, cursor - 150, cursor + 150, &p1_hz);
    if (db(p1) - db(floor) < 10) {
        id.reason = "No data signal at " + std::to_string(cursor_hz) + " Hz";
        return id;
    }

    // FSK: two tones the signal dwells on, at a standard shift.
    double low = 0, high = 0;
    if (fsk_tones(pcm, p1_hz, &low, &high)) {
        const double measured = high - low;
        double shift = 0;
        for (double s : {170.0, 200.0, 425.0, 450.0, 850.0})
            if (std::abs(measured - s) <= 0.12 * s) shift = s;
        const double baud = fsk_baud(pcm, low, high);
        const int center = int(std::lround((low + high) / 2));
        // Decoders take the nominal shift around the measured center.
        if (shift) { low = center - shift / 2; high = center + shift / 2; }
        // Show the standard shift it matched; the dwell reading runs a little narrow.
        id.bandwidth = float(shift ? shift : measured);
        id.spacing = id.bandwidth;
        id.baud = float(baud);
        if (shift == 170 && baud == 45.45) {
            Outcome best;
            bool reverse = false;
            for (bool r : {false, true}) {
                auto out = run({.kind = Kind::Rtty, .tone = int(std::lround(high)), .reverse = r}, pcm, tick);
                if (out.text.clean() > best.text.clean()) { best = std::move(out); reverse = r; }
            }
            if (best.text.convincing(12)) {
                id.mode = Mode::RTTY;
                id.tone_hz = int(std::lround(high));
                id.reverse = reverse;
                id.reason = "RTTY 45 Bd 170 Hz: " + trimmed(best.text.text);
                return id;
            }
        }
        if (shift == 170 && baud == 100.0) {
            // DSC calls and SITOR-B/NAVTEX share 100 Bd 170 Hz FSK; only the
            // decoders' checks tell them apart.
            for (bool r : {false, true}) {
                const auto dsc = run({.kind = Kind::Dsc, .tone = center, .reverse = r}, pcm, tick);
                if (!dsc.reports.empty()) {
                    id.mode = Mode::DSC; id.tone_hz = center; id.reverse = r;
                    id.reason = "DSC: " + trimmed(dsc.reports.front().text);
                    return id;
                }
            }
            // NAVTEX is SITOR-B FEC carrying ZCZC-framed bulletins: named
            // only for a complete bulletin, whatever the frequency. Any other
            // FEC-checked SITOR-B traffic after phasing is SITOR-B.
            for (bool r : {false, true}) {
                if (const auto nav = run({.kind = Kind::Navtex, .tone = center, .reverse = r}, pcm, tick); !nav.reports.empty()) {
                    id.mode = Mode::NAVTEX; id.tone_hz = center; id.reverse = r;
                    id.reason = "NAVTEX bulletin: " + trimmed(nav.reports.front().text);
                    return id;
                }
            }
            for (bool r : {false, true}) {
                const auto sitor = run({.kind = Kind::SitorB, .tone = center, .reverse = r}, pcm, tick);
                if (!sitor.reports.empty() || !sitor.statuses.empty()) {
                    id.mode = Mode::SitorB; id.tone_hz = center; id.reverse = r;
                    id.reason = "SITOR-B 100 Bd FEC: " +
                                trimmed(sitor.reports.empty() ? sitor.statuses.back() : sitor.reports.front().text);
                    return id;
                }
            }
        }
        std::snprintf(note, sizeof note, "FSK %.0f Hz shift, %.0f Bd: no decoder accepts it", measured, baud);
        id.reason = note;
        return id;
    }

    // PSK: one narrow signal; its center is the power centroid (BPSK idles
    // as two lines either side of the carrier).
    double sum = 0, weight = 0;
    int above = 0;
    for (int k = bin(p1_hz - 150); k <= bin(p1_hz + 150); ++k)
        if (db(power[k]) >= db(p1) - 10) { sum += power[k] * k * bin_hz; weight += power[k]; ++above; }
    const double width = above * bin_hz;
    if (weight > 0 && width <= 260) {
        const int carrier = int(std::lround(sum / weight));
        struct Variant { Mode mode; Kind kind; const char* name; };
        Outcome best;
        std::optional<Variant> chosen;
        for (const Variant v : {Variant{Mode::PSK31, Kind::Psk31, "PSK31"}, Variant{Mode::PSK63, Kind::Psk63, "PSK63"},
                                Variant{Mode::PSK125, Kind::Psk125, "PSK125"}}) {
            auto out = run({.kind = v.kind, .tone = carrier}, pcm, tick);
            if (out.text.clean() > best.text.clean()) { best = std::move(out); chosen = v; }
        }
        if (chosen && best.text.convincing(10)) {
            id.mode = chosen->mode;
            id.tone_hz = carrier;
            id.bandwidth = float(width);
            id.reason = std::string(chosen->name) + ": " + trimmed(best.text.text);
            return id;
        }
        std::snprintf(note, sizeof note, "Narrow signal %.0f Hz wide at %d Hz: no PSK text", width, carrier);
        id.reason = note;
        return id;
    }
    std::snprintf(note, sizeof note, "Unrecognized signal %.0f Hz wide", width);
    id.reason = note;
    return id;
}
} // namespace zdx::hf
