#include "core/hf/hf.hpp"
#include "core/hf/identify.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <stdexcept>
#include <string>

namespace {
using zdx::hf::Image;
constexpr int rate = 12000;
constexpr int rasterWidth = 1810;
constexpr int64_t origin = 22'987'654'321'003;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Independent continuous-phase FM fixture from WMO-No. 386 §5.2–5.4 and
// the Australian Bureau of Meteorology marine radiofax transmission profile.
class Wave {
public:
    explicit Wave(bool reverse = false) : reverse_(reverse) {}

    void noise(int samples) {
        for (int i = 0; i < samples; ++i) pcm.push_back(int16_t(random() * 11000));
    }

    void apt(int hz, int samples = 5 * rate) {
        for (int i = 0; i < samples; ++i)
            tone((int64_t(i) * (2 * hz) / rate) % 2 ? 255 : 0);
    }

    void blackTail() {
        for (int i = 0; i < 10 * rate; ++i) tone(0);
    }

    void phase(int count, bool symmetric = false) {
        const int start = int(pcm.size());
        for (int i = 0; i < int(std::lround(count * period)); ++i) {
            const double pos = i / period;
            tone(pos - std::floor(pos) < (symmetric ? 0.5 : 0.05) ? 255 : 0);
        }
        pictureStart = start + int(std::lround(count * period));
    }

    static int target(int row, double fraction, bool firstPhaseLike) {
        if (fraction < 0.05) return 255;
        if (!row && firstPhaseLike) return 0;
        if (fraction < 0.17) return row % 2 ? 255 : 0;
        if (fraction < 0.42) return 64;
        if (fraction < 0.78) return row % 2 ? 0 : 255;
        return 192;
    }

    void picture(double lines, bool firstPhaseLike = false) {
        const double phaseEnd = double(pictureStart);
        for (int i = 0; i < int(std::lround(lines * period)); ++i) {
            const double pos = (double(pcm.size()) - phaseEnd) / period;
            const int row = int(pos);
            tone(target(row, pos - row, firstPhaseLike));
        }
    }

    std::vector<int16_t> pcm;
    int pictureStart = 0;
    double period = 6000;
    float noiseLevel = 0;

private:
    void tone(int gray) {
        const double deviation = 800.0 * gray / 255 - 400;
        phase_ += (1900 + (reverse_ ? -deviation : deviation)) * (2 * std::numbers::pi / rate);
        if (phase_ >= 2 * std::numbers::pi) phase_ -= 2 * std::numbers::pi;
        pcm.push_back(int16_t(std::lround(11000 * std::sin(phase_) + noiseLevel * random())));
    }

    double random() {
        rng_ = 1664525 * rng_ + 1013904223;
        return double(rng_ >> 16) / 32768 - 1;
    }

    bool reverse_;
    double phase_ = 0.317;
    uint32_t rng_ = 731'185'391;
};

void feed(zdx::hf::Decoder& decoder, const Wave& wave, bool chunked = true, int64_t tick = origin) {
    constexpr std::array chunks{1, 127, 2039, 3, 441, 39, 7001, 7, 571};
    const auto samples = std::span{wave.pcm};
    for (std::size_t at = 0, k = 0; at < samples.size(); ++k) {
        const auto n = chunked ? std::min(std::size_t(chunks[k % chunks.size()]), samples.size() - at)
                               : samples.size();
        decoder.push(tick + int64_t(at), samples.subspan(at, n));
        at += n;
    }
}

struct Output {
    void take(const Image& img) {
        require(img.width == rasterWidth && img.height == img.rows && img.rows > 0, "invalid raster geometry");
        require(img.rgb.size() == std::size_t(img.width) * img.rows * 3, "RGB must contain only recovered rows");
        require(!img.mode.empty(), "missing image mode");
        images.push_back(img);
    }

    auto decoder(bool reverse = false) {
        return zdx::hf::fax({.kind = zdx::hf::Kind::Fax, .reverse = reverse},
                            {.image = [this](const Image& img) { take(img); }});
    }

    std::vector<Image> images;
};

int pixel(const Image& img, int row, int col) {
    const auto p = (std::size_t(row) * img.width + col) * 3;
    require(img.rgb[p] == img.rgb[p + 1] && img.rgb[p] == img.rgb[p + 2], "not RGB grayscale");
    return img.rgb[p];
}

void pattern(const Image& img, int rows, int64_t start, bool firstPhaseLike) {
    if (img.rows != rows)
        throw std::runtime_error("chart rows: expected " + std::to_string(rows) +
                                 ", recovered " + std::to_string(img.rows));
    require(std::abs(img.start - start) <= 10, "image timestamp not aligned to the white leading edge");
    for (int row = 0; row < img.rows; ++row) {
        for (double pos : {0.025, 0.062, 0.12, 0.158, 0.185, 0.31, 0.405, 0.433,
                           0.62, 0.766, 0.794, 0.90, 0.985}) {
            const int col = int(img.width * pos);
            int sum = 0;
            for (int d = -5; d <= 5; ++d) sum += pixel(img, row, col + d);
            require(std::abs(sum / 11 - Wave::target(row, pos, firstPhaseLike)) <= 15,
                    "chart grayscale or horizontal/vertical registration is wrong");
        }
        const double edge = !row && firstPhaseLike ? 0.05 : 0.42;
        const int col = int(std::lround(img.width * edge));
        for (int side : {-1, 1}) {
            const int expected = Wave::target(row, edge + 0.001 * side, firstPhaseLike);
            require(std::abs(pixel(img, row, col + 4 * side) - expected) <= 28,
                    "sharp edge shifted from its expected column");
        }
    }
}

// Off-air HF at low SNR: noise makes about a third of each phasing line
// read wrong and breaks single-sample edges. The chart must still lock,
// keep its geometry across rows and start on the leading edge.
void noisyPhasing() {
    Wave wave;
    wave.period = 6001.25;
    wave.noiseLevel = 12000; // the 1%-error, single-sample-edge rules failed from 6000
    wave.noise(3191);
    wave.apt(300);
    wave.phase(60);
    wave.picture(40);
    wave.apt(450);
    wave.blackTail();
    Output out;
    auto decoder = out.decoder();
    feed(*decoder, wave);
    decoder->finish();
    // The stop tone may drown in this noise (the black tail then continues
    // the chart); acquisition and geometry are what is checked here.
    require(!out.images.empty(), "noisy chart not acquired");
    const auto& img = out.images.back();
    require(img.rows >= 40, "noisy chart lost rows");
    require(std::abs(img.start - (origin + wave.pictureStart)) <= 30, "noisy chart start not on the leading edge");
    // Mean gray of the 64 and 192 bands in the first and last ten rows:
    // a wrong line period shears them into each other.
    auto band = [&](int first, double from, double to) {
        long sum = 0, n = 0;
        for (int row = first; row < first + 10; ++row)
            for (int col = int(img.width * from); col < int(img.width * to); ++col, ++n) sum += pixel(img, row, col);
        return double(sum) / double(n);
    };
    for (int first : {0, 30})
        require(std::abs(band(first, 0.20, 0.40) - 64) < 30 && std::abs(band(first, 0.80, 0.97) - 192) < 30,
                "noisy chart sheared or misregistered");
}

// V ID: a chart start is WeatherFax by its decoder; the middle of a chart,
// with no start tone or phasing in the window, by its 120 lines a minute.
// Unrelated wideband audio at the same deviation is not.
void identification() {
    Wave start;
    start.noise(3191);
    start.apt(300);
    start.phase(60);
    start.picture(19, true);
    const auto chart = zdx::hf::identify_data(start.pcm, origin, 1900, 7878100);
    require(chart.mode == zdx::Mode::Fax && chart.reason.find("chart start") != std::string::npos, "V ID missed a fax chart start");

    auto lines = [](bool periodic) {
        std::vector<int16_t> pcm;
        double phase = 0;
        uint32_t seed = 7;
        for (int n = 0; n < 40 * rate; ++n) {
            const double x = double(n % 6000) / 6000;
            const int row = n / 6000;
            seed = 1664525 * seed + 1013904223;
            const double gray = periodic ? 0.5 + 0.45 * std::sin(2 * std::numbers::pi * (3 * x + 0.02 * row))
                                         : double(seed >> 8) / 16777216.0;
            phase += 2 * std::numbers::pi * (1500 + 800 * gray) / rate;
            pcm.push_back(int16_t(std::lround(9000 * std::sin(phase))));
        }
        return pcm;
    };
    const auto middle = zdx::hf::identify_data(lines(true), origin, 1900, 7878100);
    if (middle.mode != zdx::Mode::Fax || middle.reason.find("120 lines") == std::string::npos)
        throw std::runtime_error("V ID missed fax by its line rhythm: " + middle.reason);
    require(!zdx::hf::identify_data(lines(false), origin, 1900, 7878100).mode, "V ID named random FM wideband audio");
}

void complete() {
    Wave wave;
    wave.period = 6001.25;
    wave.noiseLevel = 900;
    wave.noise(3191);
    wave.apt(300);
    wave.phase(60);
    wave.picture(19, true);
    wave.apt(450);
    wave.blackTail();
    wave.noise(7007);

    Output chunks;
    auto decoder = chunks.decoder();
    feed(*decoder, wave);
    require(chunks.images.size() == 3, "missing progressive rows or on-air stop callback");
    require(chunks.images[0].rows == 8 && !chunks.images[0].complete &&
            chunks.images[1].rows == 16 && !chunks.images[1].complete && chunks.images.back().complete,
            "stop marked complete incorrectly or no 8-row progress");
    pattern(chunks.images.back(), 19, origin + wave.pictureStart, true);
    decoder->finish();
    require(chunks.images.size() == 3, "finish duplicated the complete chart");

    Output contiguous;
    auto unchunked = contiguous.decoder();
    feed(*unchunked, wave, false);
    unchunked->finish();
    require(contiguous.images.size() == chunks.images.size(), "chunking changed image callback count");
    for (std::size_t i = 0; i < chunks.images.size(); ++i) {
        const auto& a = chunks.images[i];
        const auto& b = contiguous.images[i];
        require(a.rgb == b.rgb && a.start == b.start && a.complete == b.complete, "chunking changed chart");
    }
}

void truncated(double lines, bool shortStop) {
    Wave wave(true);
    wave.noise(431);
    wave.apt(300);
    wave.phase(60, true);
    wave.picture(lines);
    if (shortStop) wave.apt(450, 2711);

    Output out;
    auto decoder = out.decoder(true);
    feed(*decoder, wave);
    require(out.images.empty(), "truncation fixture completed before EOF");
    decoder->finish();
    require(out.images.size() == 1 && !out.images.back().complete, "truncated image marked complete or discarded");
    pattern(out.images.back(), 7, origin + wave.pictureStart, false);
}

void reacquire(bool dropout) {
    Wave first;
    first.apt(300);
    first.phase(8);
    first.picture(dropout ? 9.23 : 9.0);
    if (dropout) first.noise(2 * rate + 533);

    Wave second;
    if (!dropout) second.apt(300);
    // The WMO spec also allows receivers to acquire on phasing alone.
    second.phase(13);
    second.picture(6);
    second.apt(450);
    Output out;
    auto decoder = out.decoder();
    feed(*decoder, first);
    const int64_t next = origin + int64_t(first.pcm.size());
    feed(*decoder, second, true, next);
    decoder->finish();
    require(out.images.size() == 3 && !out.images[0].complete &&
            !out.images[1].complete && out.images[2].complete, "interrupted frame was not separated from next chart");
    require(out.images[0].rows == 8, "missing progressive image before interruption");
    pattern(out.images[1], 9, origin + first.pictureStart, false);
    pattern(out.images[2], 6, next + second.pictureStart, false);
}

void bounded() {
    Wave wave;
    wave.phase(8);
    wave.picture(2);
    int rows = 0;
    auto decoder = zdx::hf::fax({.kind = zdx::hf::Kind::Fax}, {.image = [&](const Image& img) {
        require(!img.complete, "chart past the row limit marked complete on stop");
        require(img.rows > rows && img.rows <= 3000, "chart exceeded its bounded height");
        rows = img.rows;
    }});
    feed(*decoder, wave);
    const auto row = std::span{wave.pcm}.last(6000);
    int64_t tick = origin + int64_t(wave.pcm.size());
    for (int i = 2; i < 3003; ++i, tick += 6000) decoder->push(tick, row);
    Wave stop;
    stop.apt(450);
    feed(*decoder, stop, true, tick);
    decoder->finish();
    require(rows == 3000, "chart below the limit was discarded");
}

void falseStarts() {
    Wave wave;
    wave.noise(rate * 2);
    wave.apt(450);
    wave.noise(rate);
    wave.apt(300); // Start must not render an image without phase lock.
    wave.noise(rate * 4);
    Output out;
    auto decoder = out.decoder();
    feed(*decoder, wave);
    decoder->finish();
    require(out.images.empty(), "noise or APT without phasing produced a chart");
}
}

int main() {
    identification();
    noisyPhasing();
    complete();
    truncated(7.47, false);
    truncated(7.0, false);
    truncated(7.0, true);
    reacquire(true);
    reacquire(false);
    falseStarts();
    bounded();
}
