#include "core/signal_id.hpp"

#include "core/cw/cw.hpp"
#include "core/ftx/ftx.hpp"
#include "core/js8/js8.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <fft/kiss_fftr.h>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace zdx {
namespace {

constexpr int kRate = sample_rate;
constexpr int kFft = 8192;
constexpr int kHop = kFft / 2;
constexpr int kEnvelopeBlock = 60; // 5 ms
constexpr int kMaxBurstGapFrames = 4;

constexpr double kPi = std::numbers::pi;
constexpr double kBinHz = double(kRate) / kFft;
constexpr double kFt4Spacing = double(kRate) / (0.048 * kRate); // 20.8333 Hz
constexpr double kFt4Baud = 1.0 / 0.048;
constexpr double kFt8Spacing = 6.25;
constexpr double kFt8Baud = 6.25;
constexpr double kWsprSpacing = double(kRate) / 8192.0; // 1.46484375 Hz

// WSPR pseudo-random sync vector (pr3) used to choose tone parity.
constexpr std::array<uint8_t, 162> kWsprSync{
    1,1,0,0,0,0,0,0,1,0,0,0,1,1,1,0,0,0,1,0,
    0,1,0,1,1,1,1,0,0,0,0,0,0,0,1,0,0,1,0,1,
    0,0,0,0,0,0,1,0,1,1,0,0,1,1,0,1,0,0,0,1,
    1,0,1,0,0,0,0,1,1,0,1,0,1,0,1,0,1,0,0,1,
    0,0,1,0,1,1,0,0,0,1,1,0,1,0,1,0,0,0,1,0,
    0,0,0,0,1,0,0,1,0,0,1,1,1,0,1,1,0,0,1,1,
    0,1,0,0,0,1,1,1,0,0,0,0,0,1,0,1,0,0,1,1,
    0,0,0,0,0,0,0,1,1,0,1,0,1,1,0,0,0,1,1,0,
    0,0};

int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    if (a % b != 0 && (a < 0) != (b < 0)) --q;
    return q;
}

int64_t ceil_div(int64_t a, int64_t b) { return -floor_div(-a, b); }

struct Stft {
    int nfft = kFft, hop = kHop;
    int frames = 0;
    int bin_lo = 0, bin_hi = 0, bin_count = 0;
    double bin_hz = kBinHz;
    std::vector<int> frame_pos;
    std::vector<float> frame_floor;
    std::vector<float> band_psd; // [frames][bin_count]
    std::vector<char> active;
};

Stft analyze_stft(std::span<const int16_t> pcm, double cursor_hz) {
    Stft s;
    s.bin_lo = std::clamp(static_cast<int>(std::floor((cursor_hz - 280.0) / kBinHz)),
                          1, kFft / 2 - 1);
    s.bin_hi = std::clamp(static_cast<int>(std::ceil((cursor_hz + 280.0) / kBinHz)),
                          s.bin_lo, kFft / 2 - 1);
    s.bin_count = s.bin_hi - s.bin_lo + 1;
    if (pcm.size() >= static_cast<size_t>(kFft))
        s.frames = static_cast<int>((pcm.size() - kFft) / kHop + 1);
    else
        s.frames = 1;
    s.frame_pos.resize(s.frames);
    s.frame_floor.resize(s.frames);
    s.band_psd.resize(static_cast<size_t>(s.frames) * s.bin_count);
    s.active.assign(s.frames, 0);

    std::vector<float> window(kFft);
    for (int i = 0; i < kFft; ++i)
        window[i] = 0.5f * (1.0f - std::cos(2.0f * float(kPi) * i / (kFft - 1)));
    // Reuse the FT decoder's KissFFT ABI, not the unrelated JS8 version.
    std::unique_ptr<kiss_fftr_state,decltype(&kiss_fftr_free)> plan(
        kiss_fftr_alloc(kFft,0,nullptr,nullptr),kiss_fftr_free);
    if (!plan) throw std::bad_alloc();
    std::vector<float> input(kFft);
    std::vector<kiss_fft_cpx> bins(kFft/2+1);
    auto power=[&](int b){return bins[b].r*bins[b].r+bins[b].i*bins[b].i;};

    const int act_lo = std::clamp(static_cast<int>(std::floor((cursor_hz - 80.0) / kBinHz)),
                                  s.bin_lo, s.bin_hi);
    const int act_hi = std::clamp(static_cast<int>(std::ceil((cursor_hz + 80.0) / kBinHz)),
                                  s.bin_lo, s.bin_hi);

    for (int f = 0; f < s.frames; ++f) {
        const size_t pos = static_cast<size_t>(f) * kHop;
        s.frame_pos[f] = static_cast<int>(pos);
        for (int i = 0; i < kFft; ++i) {
            const size_t idx = pos + static_cast<size_t>(i);
            input[i] = idx < pcm.size() ? static_cast<float>(pcm[idx]) * window[i] : 0.0f;
        }
        kiss_fftr(plan.get(),input.data(),bins.data());
        for (int j = 0; j < s.bin_count; ++j) {
            const int b = s.bin_lo + j;
            s.band_psd[static_cast<size_t>(f) * s.bin_count + j] = power(b);
        }
        double total_bins = 0.0;
        for (int b = 2; b < kFft / 2; ++b) total_bins += power(b);
        const float floor = static_cast<float>(total_bins / double(kFft / 2 - 2));
        s.frame_floor[f] = floor;

        double sum = 0.0;
        int count = 0;
        for (int b = act_lo; b <= act_hi; ++b) {
            const int j = b - s.bin_lo;
            if (j >= 0 && j < s.bin_count) {
                sum += s.band_psd[static_cast<size_t>(f) * s.bin_count + j];
                ++count;
            }
        }
        const double mean = count ? sum / count : 0.0;
        s.active[f] = mean > 0.0 && (floor == 0.0f || mean > static_cast<double>(floor) * 1.6);
    }
    return s;
}

struct Burst {
    std::vector<int> frames;
};

std::vector<Burst> find_bursts(const Stft& s) {
    std::vector<Burst> bursts;
    int last = -1;
    for (int f = 0; f < s.frames; ++f) {
        if (!s.active[f]) continue;
        if (bursts.empty() || f - last > kMaxBurstGapFrames) bursts.push_back({});
        bursts.back().frames.push_back(f);
        last = f;
    }
    return bursts;
}

struct Cluster {
    double width = 0.0;
    double peak_hz = 0.0;
    double centroid_hz = 0.0;
    int first_bin = 0, last_bin = 0;
};

std::optional<Cluster> evaluate_burst(const Stft& s, const Burst& burst,
                                      double cursor_hz) {
    const int bc = s.bin_count;
    std::vector<float> psd(bc, 0.0f);
    double floor = 0.0;
    for (int f : burst.frames) {
        const float* row = s.band_psd.data() + static_cast<size_t>(f) * bc;
        for (int j = 0; j < bc; ++j) psd[j] += row[j];
        floor += s.frame_floor[f];
    }
    const float inv = 1.0f / static_cast<float>(burst.frames.size());
    for (float& v : psd) v *= inv;
    floor /= static_cast<double>(burst.frames.size());

    const int pk_lo = std::clamp(static_cast<int>(std::floor((cursor_hz - 150.0) / kBinHz)),
                                 s.bin_lo, s.bin_hi);
    const int pk_hi = std::clamp(static_cast<int>(std::ceil((cursor_hz + 150.0) / kBinHz)),
                                 s.bin_lo, s.bin_hi);
    double local_peak = 0.0;
    for (int b = pk_lo; b <= pk_hi; ++b) local_peak = std::max(local_peak, double(psd[b - s.bin_lo]));
    if (!(local_peak > 0.0)) return std::nullopt;

    const double threshold = std::max(floor * 2.5, local_peak * 0.0025);
    const int scan_lo = std::clamp(static_cast<int>(std::floor((cursor_hz - 160.0) / kBinHz)),
                                   s.bin_lo, s.bin_hi);
    const int scan_hi = std::clamp(static_cast<int>(std::ceil((cursor_hz + 160.0) / kBinHz)),
                                   s.bin_lo, s.bin_hi);

    bool have = false;
    int c_first = 0, c_last = 0, last_active = 0;
    auto finish = [&](int first, int last) -> std::optional<Cluster> {
        const double lo = (first - 0.5) * kBinHz;
        const double hi = (last + 0.5) * kBinHz;
        if (cursor_hz < lo - 8.0 || cursor_hz > hi + 8.0) return std::nullopt;
        Cluster c;
        c.width = hi - lo;
        c.first_bin = first;
        c.last_bin = last;
        double best = -1.0, wsum = 0.0, fsum = 0.0;
        int best_bin = first;
        for (int b = first; b <= last; ++b) {
            const double v = psd[b - s.bin_lo];
            const double f = b * kBinHz;
            if (v > best) {
                best = v;
                best_bin = b;
            }
            const double w = std::max(0.0, v - floor);
            wsum += w;
            fsum += w * f;
        }
        double delta = 0.0;
        if (best_bin > s.bin_lo && best_bin < s.bin_hi) {
            const double l = psd[best_bin - 1 - s.bin_lo];
            const double r = psd[best_bin + 1 - s.bin_lo];
            const double den = l - 2.0 * best + r;
            if (den < 0.0) delta = std::clamp(0.5 * (l - r) / den, -0.5, 0.5);
        }
        c.peak_hz = (best_bin + delta) * kBinHz;
        c.centroid_hz = wsum > 0.0 ? fsum / wsum : c.peak_hz;
        return c;
    };

    // Clusters separated by >20 Hz cannot both be within 8 Hz of the cursor.
    for (int b=scan_lo;b<=scan_hi;++b) {
        if (psd[b-s.bin_lo]<=threshold) continue;
        if (!have || (b-last_active)*kBinHz>20.0) {
            if (have) if (auto c=finish(c_first,c_last)) return c;
            have=true;
            c_first=b;
        }
        c_last=last_active=b;
    }
    return have ? finish(c_first,c_last) : std::nullopt;
}

struct SlotChoice {
    int64_t start_tick = 0;
    size_t offset = 0;
    bool valid = false;
};

SlotChoice choose_slot(const Stft& s, const Burst& burst, int64_t pcm_tick, size_t pcm_len,
                       int64_t slot_len) {
    SlotChoice best;
    const int64_t pcm_end = pcm_tick + static_cast<int64_t>(pcm_len);
    const int64_t first_idx = ceil_div(pcm_tick, slot_len);
    for (int64_t idx = first_idx; idx * slot_len < pcm_end; ++idx) {
        const int64_t start = idx * slot_len;
        if (start < pcm_tick) continue;
        const size_t offset = static_cast<size_t>(start - pcm_tick);
        if (offset >= pcm_len) break;
        const size_t captured = std::min<size_t>(slot_len, pcm_len - offset);
        int count = 0;
        for (int f : burst.frames) {
            const int64_t center = pcm_tick + s.frame_pos[f] + kFft / 2;
            if (center >= start && center < start + slot_len) ++count;
        }
        if (count && captured==size_t(slot_len)) best={start,offset,true};
    }
    return best;
}

struct Envelope {
    std::vector<float> env;
    float lo = 0.0f, hi = 0.0f;
    double mod_depth = 0.0;
};

Envelope band_envelope(std::span<const int16_t> seg, double center_hz) {
    Envelope out;
    const int blocks = static_cast<int>(seg.size()) / kEnvelopeBlock;
    if (blocks < 4) return out;
    out.env.resize(blocks);
    const double step = 2.0 * kPi * center_hz / kRate;
    const double wr = std::cos(step), wi = std::sin(step);
    double c = 1.0, s = 0.0;
    int b = 0;
    double si = 0.0, sq = 0.0;
    for (int n = 0; n < blocks * kEnvelopeBlock; ++n) {
        const double x = seg[static_cast<size_t>(n)];
        si += x * c;
        sq += x * s;
        const double nc = c * wr - s * wi;
        s = s * wr + c * wi;
        c = nc;
        if ((n + 1) % kEnvelopeBlock == 0) {
            out.env[b++] = static_cast<float>((si * si + sq * sq) /
                                              (double(kEnvelopeBlock) * kEnvelopeBlock));
            si = sq = 0.0;
        }
    }
    // Ignore leading/trailing silence around a burst so modulation depth
    // measures the signal itself, not the capture padding.
    float peak = 0.0f;
    for (float v : out.env) peak = std::max(peak, v);
    if (!(peak > 0.0f)) {
        out.env.clear();
        return out;
    }
    int first = 0, last = static_cast<int>(out.env.size()) - 1;
    while (first < last && out.env[static_cast<size_t>(first)] < peak * 0.2f) ++first;
    while (last > first && out.env[static_cast<size_t>(last)] < peak * 0.2f) --last;
    std::vector<float> trimmed(out.env.begin() + first, out.env.begin() + last + 1);
    out.env = std::move(trimmed);
    std::vector<float> sorted = out.env;
    std::sort(sorted.begin(), sorted.end());
    out.lo = sorted[sorted.size() / 10];
    out.hi = sorted[sorted.size() * 9 / 10];
    out.mod_depth = double(out.hi - out.lo) / (double(out.hi) + double(out.lo) + 1e-12);
    return out;
}

struct CwEvidence {
    bool valid = false;
    double unit_blocks = 0.0;
    double tone_hz = 0.0;
    std::string text;
};

CwEvidence check_cw(std::span<const int16_t> seg, const Envelope& envelope, double peak_hz) {
    CwEvidence out;
    if (seg.size() < static_cast<size_t>(kRate / 4) || envelope.env.empty()) return out;
    const float thr = envelope.lo + 0.35f * (envelope.hi - envelope.lo);
    const int n = static_cast<int>(envelope.env.size());
    std::vector<char> marks(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) marks[static_cast<size_t>(i)] = envelope.env[static_cast<size_t>(i)] > thr;
    // Remove single-block noise spikes while retaining even short CW dots.
    std::vector<char> filtered = marks;
    for (int i = 1; i + 1 < n; ++i)
        filtered[static_cast<size_t>(i)] =
            (marks[static_cast<size_t>(i - 1)] + marks[static_cast<size_t>(i)] +
             marks[static_cast<size_t>(i + 1)]) >= 2;

    struct Run { int len; bool mark; };
    std::vector<Run> runs;
    for (int i = 0; i < n;) {
        const bool m = filtered[static_cast<size_t>(i)];
        int j = i;
        while (j < n && filtered[static_cast<size_t>(j)] == m) ++j;
        if (j - i >= 2) runs.push_back({j - i, m});
        i = j;
    }
    int mark_runs = 0;
    for (const auto& r : runs) if (r.mark) ++mark_runs;
    if (runs.size() < 5 || mark_runs < 2) return out;

    double best_cost = std::numeric_limits<double>::infinity();
    double best_unit = 0.0;
    for (int half = 8; half <= 100; ++half) {
        const double u = half * 0.5;
        double cost = 0.0;
        for (const auto& r : runs) {
            const double d = r.len;
            double err;
            if (r.mark) {
                err = std::min(std::abs(d - u), std::abs(d - 3 * u)) / std::max(d, u);
            } else if (d > 7 * u) {
                err = 0.0;
            } else {
                err = std::min({std::abs(d - u), std::abs(d - 3 * u), std::abs(d - 7 * u)}) /
                      std::max(d, u);
            }
            cost += err;
        }
        cost /= static_cast<double>(runs.size());
        if (cost < best_cost) {
            best_cost = cost;
            best_unit = u;
        }
    }
    if (!(best_cost < 0.35)) return out;

    const int pitch = std::clamp(static_cast<int>(std::lround(peak_hz)), 20, kRate / 2 - 20);
    CwDecoder decoder(pitch);
    std::string text = decoder.push(seg);
    text += decoder.finish();
    auto first = text.find_first_not_of(' ');
    auto last = text.find_last_not_of(' ');
    if (first == std::string::npos) return out;
    text = text.substr(first, last - first + 1);
    // Keyed noise or a pulsed tone (fax phasing) decodes as lone dots and
    // dashes: require a word of two or more characters that is not only E,
    // T and I, as real CW gives within seconds (CQ, DE, 5NN, TU).
    bool word = false;
    for (size_t at = 0; at < text.size() && !word;) {
        const size_t end = std::min(text.find(' ', at), text.size());
        const auto w = std::string_view(text).substr(at, end - at);
        word = w.size() >= 2 && w.find_first_not_of("ETI") != std::string_view::npos;
        at = end + 1;
    }
    if (!word) return out;

    out.valid = true;
    out.unit_blocks = best_unit;
    out.tone_hz = pitch;
    out.text = std::move(text);
    return out;
}

double frame_peak_stationarity(const Stft& s, const Burst& burst, const Cluster& cluster) {
    const int j0 = std::clamp(cluster.first_bin - s.bin_lo - 2, 0, s.bin_count - 1);
    const int j1 = std::clamp(cluster.last_bin - s.bin_lo + 2, 0, s.bin_count - 1);
    std::vector<double> peaks;
    peaks.reserve(burst.frames.size());
    for (int f : burst.frames) {
        const float* row = s.band_psd.data() + static_cast<size_t>(f) * s.bin_count;
        int best = j0;
        for (int j = j0; j <= j1; ++j)
            if (row[j] > row[best]) best = j;
        double delta = 0.0;
        if (best > 0 && best + 1 < s.bin_count) {
            const double l = row[best - 1], c = row[best], r = row[best + 1];
            const double den = l - 2.0 * c + r;
            if (den < 0.0) delta = std::clamp(0.5 * (l - r) / den, -0.5, 0.5);
        }
        peaks.push_back((s.bin_lo + best + delta) * kBinHz);
    }
    if (peaks.empty()) return 0.0;
    auto middle=peaks.begin()+peaks.size()/2;
    std::nth_element(peaks.begin(),middle,peaks.end());
    const double median=*middle;
    int near = 0;
    for (double p : peaks)
        if (std::abs(p - median) <= 0.70) ++near;
    return double(near) / double(peaks.size());
}

enum class WsprResult { None, Insufficient, Strong };

WsprResult check_wspr(std::span<const int16_t> pcm, int64_t pcm_tick, const Cluster& cluster) {
    constexpr int64_t kSlot = 1440000; // 120 s
    constexpr int kSymbols = 162;
    constexpr int kSymLen = 8192;
    constexpr int kBlocksPerSymbol = 64; // 128-sample block sums
    const int64_t pcm_end = pcm_tick + static_cast<int64_t>(pcm.size());
    double f_est = cluster.centroid_hz - 1.5 * kWsprSpacing;

    double cos_tab[4][kBlocksPerSymbol], sin_tab[4][kBlocksPerSymbol];
    for (int k = 0; k < 4; ++k) {
        for (int m = 0; m < kBlocksPerSymbol; ++m) {
            const double a = -2.0 * kPi * k * m / kBlocksPerSymbol;
            cos_tab[k][m] = std::cos(a);
            sin_tab[k][m] = std::sin(a);
        }
    }

    bool attempted_short = false;
    bool attempted_long = false;
    const int64_t base = floor_div(pcm_tick - 12000, kSlot) - 1;
    for (int slot_try = 0; slot_try < 4; ++slot_try) {
        const int64_t wstart = (base + slot_try) * kSlot + 12000;
        if (wstart >= pcm_end) break;
        const int64_t wend = wstart + int64_t(kSymbols) * kSymLen;
        if (wend <= pcm_tick) continue;

        int i_first = 0;
        if (wstart < pcm_tick) i_first = static_cast<int>((pcm_tick - wstart + kSymLen - 1) / kSymLen);
        int64_t rel_end = pcm_end - wstart;
        int i_last = 161;
        if (rel_end < int64_t(kSymbols) * kSymLen) i_last = static_cast<int>(rel_end / kSymLen) - 1;
        if (i_last > 161) i_last = 161;
        if (i_first < 0) i_first = 0;
        if (i_last < i_first) continue;
        int count = i_last - i_first + 1;
        if (count > 64) {
            i_last = i_first + 63;
            count = 64;
        }
        if (count < 16) {
            attempted_short = true;
            continue;
        }
        attempted_long = true;
        const double threshold = 0.35 + 1.5 / std::sqrt(static_cast<double>(count));

        for (int gi = 0; gi < 9; ++gi) {
            const double f0 = f_est + (-1.2 + 0.3 * gi);
            if (f0 <= 10.0 || f0 + 4.39 >= 5990.0) continue;
            const double step = 2.0 * kPi * f0 / kRate;
            const double wr = std::cos(step), wi = std::sin(step);
            double sync_sum = 0.0;
            int used = 0;
            for (int si = i_first; si <= i_last; ++si) {
                const size_t off = static_cast<size_t>(wstart + int64_t(si) * kSymLen - pcm_tick);
                if (off + kSymLen > pcm.size()) break;
                double yre[kBlocksPerSymbol], yim[kBlocksPerSymbol];
                double c = 1.0, s = 0.0;
                for (int m = 0; m < kBlocksPerSymbol; ++m) {
                    double br = 0.0, bi = 0.0;
                    const size_t base_off = off + static_cast<size_t>(m) * 128;
                    for (int j = 0; j < 128; ++j) {
                        const double x = pcm[base_off + static_cast<size_t>(j)];
                        br += x * c;
                        bi -= x * s;
                        const double nc = c * wr - s * wi;
                        s = s * wr + c * wi;
                        c = nc;
                    }
                    yre[m] = br;
                    yim[m] = bi;
                }
                double energy[4] = {0.0, 0.0, 0.0, 0.0};
                for (int k = 0; k < 4; ++k) {
                    double sr = 0.0, sq = 0.0;
                    for (int m = 0; m < kBlocksPerSymbol; ++m) {
                        sr += yre[m] * cos_tab[k][m] - yim[m] * sin_tab[k][m];
                        sq += yre[m] * sin_tab[k][m] + yim[m] * cos_tab[k][m];
                    }
                    energy[k] = sr * sr + sq * sq;
                }
                const double total = energy[0] + energy[1] + energy[2] + energy[3];
                if (!(total > 0.0)) continue;
                const bool odd = kWsprSync[static_cast<size_t>(si)] != 0;
                const double expected = odd ? energy[1] + energy[3] : energy[0] + energy[2];
                sync_sum += (2.0 * expected - total) / total;
                ++used;
            }
            if (used < 16) continue;
            if (sync_sum / used >= threshold) return WsprResult::Strong;
        }
    }
    if (attempted_long) return WsprResult::None;
    return attempted_short ? WsprResult::Insufficient : WsprResult::None;
}

std::string trim_text(std::string_view text, size_t max_chars) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    if (text.size() > max_chars) {
        text = text.substr(0, max_chars >= 3 ? max_chars - 3 : max_chars);
        if (max_chars >= 3) {
            std::string s(text);
            s += "...";
            return s;
        }
    }
    return std::string(text);
}

std::string decoded_reason(std::string_view label, std::string_view text) {
    constexpr size_t kMaxReason = 48;
    std::string out(label);
    const size_t room = kMaxReason > out.size() ? kMaxReason - out.size() : 0;
    out += trim_text(text, room);
    return out;
}

struct Decoded {
    Mode mode;
    std::string text;
    double hz;
    double bandwidth;
    double spacing;
    double baud;
    double period;
    double tone_span;
};

bool covers_cursor(double hz, double tone_span, double cursor) {
    return cursor >= hz - 12.0 && cursor <= hz + tone_span + 12.0;
}

} // namespace

SignalId identify_signal(std::span<const int16_t> pcm_in, int64_t tick_in, int cursor_hz) {
    SignalId out;
    constexpr size_t kMaxSamples = 60u * kRate;
    if (pcm_in.empty()) {
        out.reason = "Window too short";
        return out;
    }
    if (pcm_in.size() > kMaxSamples) {
        const size_t skip = pcm_in.size() - kMaxSamples;
        pcm_in = pcm_in.subspan(skip);
        tick_in += static_cast<int64_t>(skip);
    }
    if (pcm_in.size() < static_cast<size_t>(kRate / 8)) {
        out.reason = "Window too short";
        return out;
    }
    if (cursor_hz < 0 || cursor_hz > kRate / 2) {
        out.reason = "Cursor outside audio band";
        return out;
    }
    const double cursor = static_cast<double>(cursor_hz);

    bool any_sample = false;
    for (int16_t x : pcm_in) {
        if (x != 0) {
            any_sample = true;
            break;
        }
    }
    if (!any_sample) {
        out.reason = "No signal at " + std::to_string(cursor_hz) + " Hz";
        return out;
    }

    Stft stft = analyze_stft(pcm_in, cursor);
    std::vector<Burst> bursts = find_bursts(stft);

    std::optional<Cluster> selected;
    int selected_burst = -1;
    for (int bi = static_cast<int>(bursts.size()) - 1; bi >= 0 && !selected; --bi) {
        selected = evaluate_burst(stft, bursts[static_cast<size_t>(bi)], cursor);
        if (selected) selected_burst = bi;
    }
    if (!selected) {
        out.reason = "No signal at " + std::to_string(cursor_hz) + " Hz";
        return out;
    }
    const Burst& burst = bursts[static_cast<size_t>(selected_burst)];
    const Cluster& cluster = *selected;

    // Time span around the selected burst for envelope and CW analysis.
    int first_pos = stft.frame_pos[burst.frames.front()];
    int last_end = stft.frame_pos[burst.frames.back()] + stft.nfft;
    int seg_lo = std::max(0, first_pos - 2 * stft.nfft);
    int seg_hi = std::min<int>(static_cast<int>(pcm_in.size()), last_end + 2 * stft.nfft);
    if (seg_hi < seg_lo) seg_hi = seg_lo;
    auto seg = pcm_in.subspan(static_cast<size_t>(seg_lo), static_cast<size_t>(seg_hi - seg_lo));
    Envelope envelope = band_envelope(seg, cluster.peak_hz);
    CwEvidence cw;
    if (envelope.mod_depth >= 0.25) cw = check_cw(seg, envelope, cluster.peak_hz);

    // Decode aligned slots overlapping this active burst.
    std::vector<Decoded> decoded;
    auto add_decoded = [&](Mode mode, const Messages& messages, double spacing, double baud,
                           double period, double bandwidth, int tones) {
        const double tone_span = (tones - 1) * spacing;
        for (const Message& m : messages) {
            if (!(m.hz > 0.0f) || !std::isfinite(m.hz)) continue;
            if (!covers_cursor(m.hz, tone_span, cursor)) continue;
            bool duplicate = false;
            for (const Decoded& d : decoded)
                if (d.mode == mode && d.text == m.text && std::abs(d.hz - m.hz) < 2.0) {
                    duplicate = true;
                    break;
                }
            if (!duplicate)
                decoded.push_back({mode, m.text, m.hz, bandwidth, spacing, baud, period, tone_span});
        }
    };

    if (cluster.width >= 30.0 && cluster.width <= 85.0) {
        if (SlotChoice choice = choose_slot(stft, burst, tick_in, pcm_in.size(), 180000);
            choice.valid) {
            const auto slot=pcm_in.subspan(choice.offset,slot_samples(Mode::FT8));
            add_decoded(Mode::FT8, decode_ftx(Mode::FT8, slot), kFt8Spacing, kFt8Baud, 15.0,
                        kFt8Baud * 8.0, 8);
            const int64_t utc = choice.start_tick / kRate;
            add_decoded(Mode::JS8, Js8Decoder{}.decode(slot, utc), kFt8Spacing, kFt8Baud, 15.0,
                        kFt8Baud * 8.0, 8);
        }
    }
    if (cluster.width >= 45.0 && cluster.width <= 150.0) {
        if (SlotChoice choice = choose_slot(stft, burst, tick_in, pcm_in.size(), 90000);
            choice.valid) {
            const auto slot=pcm_in.subspan(choice.offset,slot_samples(Mode::FT4));
            add_decoded(Mode::FT4, decode_ftx(Mode::FT4, slot), kFt4Spacing, kFt4Baud, 7.5,
                        kFt4Spacing * 4.0, 4);
        }
    }

    const double stationarity = frame_peak_stationarity(stft, burst, cluster);
    const bool carrier_present =
        stationarity >= 0.70 && (envelope.mod_depth < 0.30 || cluster.width > 25.0);

    if (decoded.size() > 1) {
        out.reason = "Overlapping signals at cursor";
        return out;
    }
    if (decoded.size() == 1) {
        if (carrier_present) {
            out.reason = "Carrier overlaps signal";
            return out;
        }
        if (cw.valid) {
            out.reason = "Overlapping signals at cursor";
            return out;
        }
        const Decoded& d = decoded.front();
        out.mode = d.mode;
        out.bandwidth = static_cast<float>(d.bandwidth);
        out.spacing = static_cast<float>(d.spacing);
        out.baud = static_cast<float>(d.baud);
        out.period = static_cast<float>(d.period);
        switch (d.mode) {
        case Mode::FT4: out.reason = decoded_reason("FT4: ", d.text); break;
        case Mode::FT8: out.reason = decoded_reason("FT8: ", d.text); break;
        case Mode::JS8: out.reason = decoded_reason("JS8 Normal: ", d.text); break;
        default: break;
        }
        return out;
    }

    // CW is one keyed tone: keyed sidebands keep it under about 100 Hz. Wider
    // keyed clusters are multi-tone modes (Olivia, MFSK), measured 170 Hz live.
    if (cw.valid && cluster.width <= 120.0) {
        out.mode = Mode::CW;
        out.bandwidth = static_cast<float>(cluster.width);
        out.baud = static_cast<float>(double(kRate / kEnvelopeBlock) / cw.unit_blocks);
        out.tone_hz = static_cast<int>(std::lround(cw.tone_hz));
        out.reason = decoded_reason("CW: ", cw.text);
        return out;
    }

    if (carrier_present) {
        out.bandwidth = static_cast<float>(cluster.width);
        out.reason = cluster.width > 25.0 ? "Carrier overlaps signal" : "Unmodulated carrier";
        return out;
    }

    if (envelope.mod_depth < 0.40 && cluster.width <= 35.0) {
        const WsprResult wr = check_wspr(pcm_in, tick_in, cluster);
        if (wr == WsprResult::Strong) {
            out.mode = Mode::WSPR;
            out.bandwidth = static_cast<float>(4.0 * kWsprSpacing);
            out.spacing = static_cast<float>(kWsprSpacing);
            out.baud = static_cast<float>(kWsprSpacing);
            out.period = 120.0f;
            out.reason = "WSPR sync (partial 120 s)";
            return out;
        }
        if (wr == WsprResult::Insufficient) {
            out.bandwidth = static_cast<float>(cluster.width);
            out.reason = "Insufficient WSPR window";
            return out;
        }
    }

    out.bandwidth = static_cast<float>(cluster.width);
    out.reason = "Unrecognized modulation";
    return out;
}

} // namespace zdx
