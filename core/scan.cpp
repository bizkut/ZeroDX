#include "core/scan.hpp"
#include "core/kiwi/kiwi.hpp"
#include "core/net.hpp"
#include "core/rtl_tcp.hpp"
#include "core/rtl_usb.hpp"
#include "core/spy.hpp"
#include <fft/kiss_fft.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>

namespace zdx {
namespace {
constexpr double usable = 0.4;       // fraction of the rate on either side of center
constexpr int carrier_hz = 120, quiet_hz = 400, dc_guard_hz = 300;

// Half the measured span around a channel.
int region(const ScanPlan& plan, double rate) {
    return plan.bandwidth ? plan.bandwidth / 2 : std::min({plan.step / 2, 4000, int(usable * rate) - 200});
}

class Spectrum {
public:
    // 25 Hz bins resolve an AM carrier; channel power needs only about 16
    // bins per channel, which keeps the FFT small at wide rates.
    Spectrum(double rate, int bandwidth) {
        const double bin = bandwidth ? std::max(25.0, bandwidth / 16.0) : 25.0;
        while (rate / n > bin) n *= 2;
        plan.reset(kiss_fft_alloc(n, 0, nullptr, nullptr));
        window.resize(n);
        for (int i = 0; i < n; ++i) window[i] = float(0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / n));
        block.resize(n);
        in.resize(n);
        out.resize(n);
        power.assign(n, 0);
    }
    int size() const { return n; }
    void push(std::span<const IQ> iq) {
        for (auto sample : iq) {
            block[fill++] = sample;
            if (fill < n) continue;
            for (int i = 0; i < n; ++i) in[i] = {block[i].real() * window[i], block[i].imag() * window[i]};
            kiss_fft(plan.get(), in.data(), out.data());
            for (int i = 0; i < n; ++i) power[(i + n / 2) % n] += out[i].r * out[i].r + out[i].i * out[i].i;
            std::copy(block.begin() + n / 2, block.end(), block.begin()); // 50% overlap
            fill = n / 2;
        }
    }
    // Power is indexed from -rate/2 (bin 0) to just below +rate/2.
    float level(double rate, double offset, int half) const {
        const double bin = rate / n;
        auto index = [&](double hz) { return std::clamp(int(std::lround(hz / bin)) + n / 2, 0, n - 1); };
        float carrier = 0;
        for (int k = index(offset - carrier_hz); k <= index(offset + carrier_hz); ++k) carrier = std::max(carrier, power[k]);
        std::vector<float> noise;
        for (int k = index(offset - half); k <= index(offset + half); ++k)
            if (std::abs((k - n / 2) * bin - offset) >= quiet_hz) noise.push_back(power[k]);
        if (noise.empty()) return 0;
        auto middle = noise.begin() + noise.size() / 2;
        std::nth_element(noise.begin(), middle, noise.end());
        constexpr float floor = 1e-20f;
        return 10 * std::log10((carrier + floor) / (*middle + floor));
    }
    // Noise floor of the usable span: the 10th percentile of its bins, which
    // holds while most channels are occupied. The DC bin is skipped.
    float floor(double rate) const {
        const double bin = rate / n;
        const int reach = int(usable * rate / bin);
        std::vector<float> bins;
        for (int k = std::max(0, n / 2 - reach); k <= std::min(n - 1, n / 2 + reach); ++k)
            if (k != n / 2) bins.push_back(power[k]);
        auto tenth = bins.begin() + bins.size() / 10;
        std::nth_element(bins.begin(), tenth, bins.end());
        return *tenth;
    }
    // Mean power over +/-half around offset against the floor, in dB.
    float power_level(double rate, double offset, int half, float noise) const {
        const double bin = rate / n;
        double sum = 0;
        int count = 0;
        for (int k = 0; k < n; ++k) {
            const double hz = (k - n / 2) * bin;
            if (k == n / 2 || std::abs(hz - offset) > half) continue;
            sum += power[k];
            ++count;
        }
        constexpr double tiny = 1e-20;
        return count ? float(10 * std::log10((sum / count + tiny) / (noise + tiny))) : 0.f;
    }
private:
    struct Free { void operator()(kiss_fft_cfg cfg) const { kiss_fft_free(cfg); } };
    int n = 256, fill = 0;
    std::unique_ptr<std::remove_pointer_t<kiss_fft_cfg>, Free> plan;
    std::vector<float> window;
    std::vector<IQ> block;
    std::vector<kiss_fft_cpx> in, out;
    std::vector<float> power;
};
}

void scan_channels(const ScanPlan& plan, bool avoid_dc, int min_rate, const ScanCapture& capture,
                   const ScanSink& sink, std::stop_token stop) {
    const auto& ch = plan.channels;
    if (!std::ranges::is_sorted(ch) || plan.step <= 0) throw std::invalid_argument("Invalid scan plan");
    std::optional<double> known;
    std::vector<ScanLevel> levels;
    size_t i = 0;
    while (i < ch.size() && !stop.stop_requested()) {
        const double assumed = known.value_or(min_rate);
        const double reach = usable * assumed - region(plan, assumed);
        const int shift = avoid_dc && reach >= plan.step / 2 ? plan.step / 2 : 0;
        size_t j = i;
        while (j + 1 < ch.size() && ch[j + 1] - ch[i] <= 2 * (reach - shift)) ++j;
        int center = ch[i] + (ch[j] - ch[i]) / 2;
        if (shift && std::any_of(ch.begin() + i, ch.begin() + j + 1,
                                 [&](int hz) { return std::abs(hz - center) < dc_guard_hz; }))
            center += shift;

        std::unique_ptr<Spectrum> spectrum;
        double rate = 0;
        long settle = 0, need = 0;
        capture(center, min_rate, [&](uint32_t, double r, std::span<const IQ> iq) {
            if (stop.stop_requested()) return false;
            if (!spectrum) {
                if (!std::isfinite(r) || r < 10000) throw std::runtime_error("Bad IQ sample rate");
                rate = r;
                spectrum = std::make_unique<Spectrum>(r, plan.bandwidth);
                settle = std::lround(r * plan.settle_ms / 1000);
                need = std::max<long>(std::lround(r * plan.measure_ms / 1000), spectrum->size());
            }
            const auto skip = std::min<long>(settle, iq.size());
            settle -= skip;
            iq = iq.subspan(skip);
            const auto take = std::min<long>(need, iq.size());
            spectrum->push(iq.first(take));
            need -= take;
            return need > 0;
        });
        if (stop.stop_requested()) return;
        if (!spectrum || need > 0) throw std::runtime_error("Receiver stream ended during scan");

        const int half = region(plan, rate);
        const double fits = usable * rate - half;
        const bool all = std::all_of(ch.begin() + i, ch.begin() + j + 1,
                                     [&](int hz) { return std::abs(hz - center) <= fits; });
        if (!all) {
            // Planned with a rate the source did not grant: replan this window.
            if (known == rate) throw std::runtime_error("Receiver bandwidth too narrow to scan");
            known = rate;
            continue;
        }
        known = rate;
        levels.clear();
        const float noise = plan.bandwidth ? spectrum->floor(rate) : 0.f;
        for (size_t k = i; k <= j; ++k)
            levels.push_back({ch[k], plan.bandwidth ? spectrum->power_level(rate, ch[k] - center, half, noise)
                                                    : spectrum->level(rate, ch[k] - center, half)});
        if (!sink(levels)) return;
        i = j + 1;
    }
}

void run_scan(const Receiver& r, const ScanPlan& plan, const ScanSink& sink, std::stop_token stop) {
    if (r.source == Source::Replay) throw std::invalid_argument("Scanning requires a live source");
    TcpStopScope tcp_stop(stop, r.public_directory);
    const auto port = [&](int fallback) { return r.port ? r.port : fallback; };
    const bool kiwi = r.source == Source::Kiwi || r.source == Source::KiwiIQ;
    // Spy: connection setup dominates (~2.1 s per window on the Cardputer), so
    // a 96 kS/s window (six 10 kHz channels) halves a 48 kS/s scan.
    // Channel-power scans (VHF/UHF) ask for 1 MS/s, or what the server streams.
    const int spy_rate = plan.bandwidth ? int(r.bandwidth > 0 ? std::min<int64_t>(1'000'000, r.bandwidth) : 1'000'000)
                         : r.bandwidth > 0 && r.bandwidth < 96000 ? (r.bandwidth < 48000 ? 12000 : 48000) : 96000;
    // Channel power on an RTL-SDR: its 240 kS/s default holds one FM channel
    // per connection (206 for the band, 5 minutes); 1.024 MS/s holds eight.
    const int rtl_rate = plan.bandwidth ? std::max(int(r.rtl.rate), 1'024'000) : int(r.rtl.rate);
    const int min_rate = r.source == Source::Spy ? spy_rate : kiwi ? 12000 : rtl_rate;
    std::optional<RtlUsb> usb; // one opening for the whole scan
    ScanCapture capture = [&](int center, int rate, IqSink iq) {
        try {
            if (kiwi) {
                const char* password = std::getenv("ZERODX_KIWI_PASSWORD");
                receive_kiwi_iq({r.host, port(8073), center, password ? password : ""}, iq);
            } else if (r.source == Source::Spy) {
                receive_spy(r.host, port(5555), uint32_t(center), iq, rate, r.public_directory);
            } else {
                auto rtl = r.rtl;
                rtl.center_hz = uint32_t(center) + uint32_t(r.offset);
                rtl.rate = uint32_t(rate);
                if (r.source == Source::Usb) {
                    if (!usb) usb.emplace(r.host, rtl);
                    usb->receive(rtl.center_hz, iq);
                } else receive_rtl_tcp(r.host, port(1234), rtl, iq, 0);
            }
        } catch (const TransportCancelled&) {
            if (!stop.stop_requested()) throw;
        }
    };
    scan_channels(plan, !kiwi, min_rate, capture, sink, stop);
}
}
