#include <fftw3.h>
#include <sndfile.h>

#include <algorithm>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr int kAudioRate = 12000;
constexpr int kIqRate = 48000;
constexpr int kCenter = 14'086'000;
constexpr int kSeconds = 120;
constexpr size_t kCaptureSamples = size_t(kSeconds) * kIqRate;

struct FftwMemory {
    void operator()(void* pointer) const { fftwf_free(pointer); }
};
using FftwComplex = std::unique_ptr<fftwf_complex, FftwMemory>;

// Positive-frequency analytic signal of real 12 kHz mono audio, resampled to
// 48 kHz in one transform. A real signal multiplied only by a carrier would
// create a mirrored baseband; this keeps USB one-sided about the channel dial.
std::vector<std::complex<float>> analytic_4x(const std::vector<float>& audio) {
    size_t n = 1;
    while (n < audio.size()) n <<= 1;
    const size_t m = n * 4;
    FftwComplex input(static_cast<fftwf_complex*>(fftwf_malloc(n * sizeof(fftwf_complex))));
    FftwComplex output(static_cast<fftwf_complex*>(fftwf_malloc(m * sizeof(fftwf_complex))));
    if (!input || !output) throw std::runtime_error("FFT allocation failed");
    std::memset(input.get(), 0, n * sizeof(fftwf_complex));
    for (size_t i = 0; i < audio.size(); ++i) input.get()[i][0] = audio[i];

    fftwf_plan forward = fftwf_plan_dft_1d(int(n), input.get(), input.get(), FFTW_FORWARD, FFTW_ESTIMATE);
    if (!forward) throw std::runtime_error("forward FFT plan failed");
    fftwf_execute(forward);
    fftwf_destroy_plan(forward);

    std::memset(output.get(), 0, m * sizeof(fftwf_complex));
    constexpr float L = 4.0f;
    // Longer transform at 4x the sample rate uses the same physical
    // frequencies in the first bins; the rest stays zero.
    output.get()[0][0] = input.get()[0][0] * L;
    output.get()[0][1] = input.get()[0][1] * L;
    for (size_t k = 1; k < n / 2; ++k) {
        output.get()[k][0] = input.get()[k][0] * (2 * L);
        output.get()[k][1] = input.get()[k][1] * (2 * L);
    }
    output.get()[n / 2][0] = input.get()[n / 2][0] * L;
    output.get()[n / 2][1] = input.get()[n / 2][1] * L;

    fftwf_plan inverse = fftwf_plan_dft_1d(int(m), output.get(), output.get(), FFTW_BACKWARD, FFTW_ESTIMATE);
    if (!inverse) throw std::runtime_error("inverse FFT plan failed");
    fftwf_execute(inverse);
    fftwf_destroy_plan(inverse);

    const float scale = 1.0f / float(m);
    std::vector<std::complex<float>> result(audio.size() * 4);
    for (size_t i = 0; i < result.size(); ++i)
        result[i] = {output.get()[i][0] * scale, output.get()[i][1] * scale};
    return result;
}

std::vector<float> read_wav(const std::filesystem::path& path, sf_count_t frames) {
    SF_INFO info{};
    std::unique_ptr<SNDFILE, decltype(&sf_close)> file(sf_open(path.c_str(), SFM_READ, &info), sf_close);
    if (!file) throw std::runtime_error(path.string() + ": " + sf_strerror(nullptr));
    if (info.channels != 1 || info.samplerate != kAudioRate || info.frames != frames)
        throw std::runtime_error(path.string() + ": expected " + std::to_string(frames) +
                                 " frames of 12 kHz mono PCM16");
    std::vector<float> audio(static_cast<size_t>(frames));
    if (sf_readf_float(file.get(), audio.data(), frames) != frames)
        throw std::runtime_error(path.string() + ": short WAV read");
    for (float& sample : audio) sample = std::clamp(sample, -1.0f, 1.0f);
    return audio;
}

std::vector<float> read_js8_tones(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("cannot open JS8 tones: " + path.string());
    double hz = 0;
    std::string expected, tones;
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with("hz=")) hz = std::stod(line.substr(3));
        else if (line.starts_with("expected=")) expected = line.substr(9);
        else if (line.starts_with("tones=")) tones = line.substr(6);
    }
    if (!(hz > 0) || expected.empty() || tones.size() != 79 ||
        tones.find_first_not_of("01234567") != std::string::npos)
        throw std::runtime_error("invalid JS8 known-answer tones: " + path.string());

    constexpr int symbol = 1920; // 160 ms at 12 kHz
    constexpr int cursor0 = kAudioRate / 2;
    std::vector<float> audio(15 * kAudioRate, 0.0f);
    int cursor = cursor0;
    double phase = 0;
    constexpr double cycle = 2 * std::numbers::pi;
    for (char tone : tones) {
        const double step = cycle * (hz + (tone - '0') * 6.25) / kAudioRate;
        for (int n = 0; n < symbol; ++n, ++cursor) {
            audio[size_t(cursor)] = float(std::sin(phase));
            phase += step;
            if (phase > cycle) phase -= cycle;
        }
    }
    return audio;
}

void add_channel(std::vector<std::complex<float>>& capture,
                 std::vector<float> audio, int dial) {
    float peak = 0;
    for (float sample : audio) peak = std::max(peak, std::abs(sample));
    if (!(peak > 0)) throw std::runtime_error("empty audio channel");
    for (float& sample : audio) sample /= peak;

    auto analytic = analytic_4x(audio);
    if (analytic.size() > capture.size()) analytic.resize(capture.size());
    const double offset = double(dial - kCenter);
    const double step = 2 * std::numbers::pi * offset / kIqRate;
    for (size_t i = 0; i < analytic.size(); ++i) {
        const double phase = step * double(i);
        const std::complex<float> lo(float(std::cos(phase)), float(std::sin(phase)));
        capture[i] += analytic[i] * lo;
    }
}

} // namespace

int main(int argc, char** argv) try {
    if (argc != 6) {
        std::cerr << "usage: " << argv[0]
                  << " OUTPUT_DIR FT8_WAV FT4_WAV JS8_TONES WSPR_WAV\n";
        return 2;
    }
    const std::filesystem::path output = argv[1];
    const std::filesystem::path ft8_wav = argv[2], ft4_wav = argv[3];
    const std::filesystem::path js8_tones = argv[4], wspr_wav = argv[5];
    std::filesystem::create_directories(output);

    constexpr int dials[] = {14'074'000, 14'078'000, 14'080'000, 14'095'600};
    std::vector<std::complex<float>> capture(kCaptureSamples, {0.0f, 0.0f});
    // All four channels start at slot 0 so one
    // 120 s capture covers FT8/FT4/JS8 slots and the full WSPR slot.
    add_channel(capture, read_wav(ft8_wav, 15 * kAudioRate), dials[0]);
    add_channel(capture, read_js8_tones(js8_tones), dials[1]);
    add_channel(capture, read_wav(ft4_wav, 15 * kAudioRate / 2), dials[2]);
    add_channel(capture, read_wav(wspr_wav, kSeconds * kAudioRate), dials[3]);

    float peak = 0;
    for (const auto& sample : capture)
        peak = std::max({peak, std::abs(sample.real()), std::abs(sample.imag())});
    if (!(peak > 0) || !std::isfinite(peak)) throw std::runtime_error("empty mixed capture");
    // One linear gain preserves every channel's dynamic range while using the
    // unsigned 8-bit range without clipping.
    const float scale = 0.98f / peak;
    std::vector<uint8_t> bytes(kCaptureSamples * 2);
    auto encode = [](float value) {
        const long level = std::lround(double(value) * 128.0 + 127.5);
        return uint8_t(std::clamp(level, 0L, 255L));
    };
    for (size_t i = 0; i < capture.size(); ++i) {
        bytes[2 * i] = encode(capture[i].real() * scale);
        bytes[2 * i + 1] = encode(capture[i].imag() * scale);
    }
    const std::filesystem::path path = output / "multi.cu8";
    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("cannot write " + path.string());
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    if (!out) throw std::runtime_error("failed writing " + path.string());
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
