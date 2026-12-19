#include "core/wspr/wspr.hpp"

#include <fftw3.h>

extern "C" {
#include "wsprd.h"
}

#include <array>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace zdx {
namespace {

constexpr int slot_seconds = 120;
constexpr int audio_samples = slot_seconds * sample_rate;
constexpr int baseband_samples = slot_seconds * 375;
constexpr int center_bin = slot_seconds * 1500;

struct FftBufferDeleter {
    void operator()(fftwf_complex* data) const { fftwf_free(data); }
};
using FftBuffer = std::unique_ptr<fftwf_complex[], FftBufferDeleter>;

FftBuffer allocate_fft(int length) {
    FftBuffer data(fftwf_alloc_complex(length));
    if (!data) throw std::bad_alloc();
    return data;
}

// Crop the positive-frequency spectrum around 1500 Hz, then transform back
// at 375 Hz complex. Both FFTs cover the same slot, so they share bin spacing.
void downconvert(std::span<const int16_t> pcm, float* i, float* q) {
    auto baseband = allocate_fft(baseband_samples);
    {
        auto audio = allocate_fft(audio_samples / 2 + 1);
        // FFTW's in-place real format has room for two trailing padding samples.
        auto* real = reinterpret_cast<float*>(audio.get());
        const auto plan = fftwf_plan_dft_r2c_1d(audio_samples, real, audio.get(), FFTW_ESTIMATE);
        if (!plan) throw std::runtime_error("WSPR: could not plan audio FFT");
        for (int k = 0; k < audio_samples; ++k) real[k] = pcm[k] / 32768.0f;
        fftwf_execute(plan);
        fftwf_destroy_plan(plan);

        for (int k = 0; k < baseband_samples; ++k) {
            const int bin = center_bin + (k < baseband_samples / 2 ? k : k - baseband_samples);
            baseband[k][0] = audio[bin][0];
            baseband[k][1] = audio[bin][1];
        }
    }

    const auto plan = fftwf_plan_dft_1d(baseband_samples, baseband.get(), baseband.get(),
                                       FFTW_BACKWARD, FFTW_ESTIMATE);
    if (!plan) throw std::runtime_error("WSPR: could not plan baseband FFT");
    fftwf_execute(plan);
    fftwf_destroy_plan(plan);
    for (int k = 0; k < baseband_samples; ++k) {
        i[k] = baseband[k][0] / 1000.0f;
        q[k] = baseband[k][1] / 1000.0f;
    }
}

} // namespace

Messages decode_wspr(std::span<const int16_t> pcm, int64_t utc_seconds, int dial_hz) {
    if (pcm.size() != audio_samples || utc_seconds % slot_seconds != 0) return {};

    // FFTW execution is thread-safe but its planner (also used by wspr_decode)
    // is not. Serialize complete decoder calls, without changing global FFTW settings.
    static std::mutex decoder_mutex;
    std::lock_guard lock(decoder_mutex);
    auto iq = std::make_unique_for_overwrite<float[]>(2 * baseband_samples);
    float* i = iq.get();
    float* q = i + baseband_samples;
    downconvert(pcm, i, q);

    decoder_options options{};
    options.freq = dial_hz;
    options.npasses = 2;
    options.subtraction = 1;
    std::array<decoder_results, MAX_UNIQUES> spots;
    int count = 0;
    if (wspr_decode(i, q, baseband_samples, options, spots.data(), &count) != 0)
        throw std::bad_alloc();

    Messages messages;
    messages.reserve(count);
    for (int k = 0; k < count; ++k) {
        const auto& spot = spots[k];
        messages.push_back({spot.message, static_cast<float>(spot.freq * 1e6 - dial_hz), spot.dt});
    }
    return messages;
}

} // namespace zdx
