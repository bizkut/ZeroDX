#include "core/hf/hf.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace zdx::hf {
namespace {
// WMO-No. 386 (2023), Part III §5: IOC 576, 120 LPM, 1900 Hz ±400 Hz.
// Width is the full scan (including the dead sector), at square-pixel scale.
constexpr int width = 1810; // round(576 * pi)
constexpr int maxRows = 3000;
constexpr int nominalLine = sample_rate / 2;
constexpr int phaseLines = 60;
constexpr int blockSize = sample_rate / 50; // integer cycles of both APT rates
constexpr int aptBlocks = 75; // 1.5 s of sustained control modulation
constexpr int filterDelay = 9;
// Phasing edges on noisy HF: the deviation is averaged over 8 samples and a
// level must hold for 48 samples (4 ms, against a 25 ms phasing pulse) before
// it counts. Edge times are corrected for the average's 3.5-sample delay.
constexpr int edgeAverage = 8;
constexpr int edgeHold = 48;
// A phasing line may disagree with the pulse pattern on up to 40% of its
// samples (noisy HF: 29% median off air); chart lines measured 65% or more.
constexpr int phaseErrorLimit = nominalLine * 2 / 5;
constexpr float pi = std::numbers::pi_v<float>;

struct Iq {
    float i = 0, q = 0;
    float power() const { return i * i + q * q; }
};

// Mix to complex baseband, suppress the other side of the real input spectrum,
// and measure one-sample phase differences. Keep bandwidth for the fast APT
// modulation instead of using a narrow black/white tone correlator.
class Discriminator {
public:
    float push(float pcm) {
        if (++head_ == int(delay_.size())) head_ = 0;
        const auto osc = oscillator_[osc_];
        if (++osc_ == int(oscillator_.size())) osc_ = 0;
        delay_[head_] = {pcm * osc.i, pcm * osc.q};
        const Iq* data = delay_.data();
        int mid = wrap(head_ - filterDelay);
        Iq iq{data[mid].i * taps_[0], data[mid].q * taps_[0]};
        for (int j = 1; j <= filterDelay; ++j) {
            const auto a = data[wrap(mid - j)];
            const auto b = data[wrap(mid + j)];
            iq.i += taps_[j] * (a.i + b.i);
            iq.q += taps_[j] * (a.q + b.q);
        }
        power = iq.power();
        const float cross = previous_.i * iq.q - previous_.q * iq.i;
        const float dot = previous_.i * iq.i + previous_.q * iq.q;
        previous_ = iq;
        return std::atan2(cross, dot) * (sample_rate / (2 * pi * 400));
    }

    float power = 0;

private:
    static constexpr int filterSize = 2 * filterDelay + 1;
    static int wrap(int n) {
        return n < 0 ? n + filterSize : n >= filterSize ? n - filterSize : n;
    }
    inline static const auto oscillator_ = [] {
        std::array<Iq, 120> table{}; // 1900/12000 = 19/120
        for (int i = 0; i < int(table.size()); ++i) {
            const float angle = 2 * pi * float((i * 19) % 120) / 120;
            table[i] = {std::cos(angle), -std::sin(angle)};
        }
        return table;
    }();
    inline static const auto taps_ = [] {
        constexpr float cutoff = 1400.f / sample_rate;
        std::array<float, filterDelay + 1> taps{2 * cutoff};
        float sum = taps[0];
        for (int i = 1; i <= filterDelay; ++i) {
            const float window = 0.54f + 0.46f * std::cos(pi * i / filterDelay);
            taps[i] = window * std::sin(2 * pi * cutoff * i) / (pi * i);
            sum += 2 * taps[i];
        }
        for (auto& tap : taps) tap /= sum;
        return taps;
    }();
    std::array<Iq, filterSize> delay_{};
    Iq previous_{};
    int head_ = 0, osc_ = 0;
};

struct Goertzel {
    explicit Goertzel(int hz) : coeff(2 * std::cos(2 * pi * hz / sample_rate)) {}
    void add(float sample) {
        const float next = sample + coeff * a - b;
        b = a;
        a = next;
    }
    float energy() const { return a * a + b * b - coeff * a * b; }
    void clear() { a = b = 0; }
    float coeff, a = 0, b = 0;
};

// Fit both phase and period across all locked phasing edges rather than
// extrapolating a 6000-sample line indefinitely on imperfect sample clocks.
// Edges are fitted by line number, so a phasing line whose edge was lost to
// noise leaves a gap instead of ending the fit. Input is resampled to 12 kHz,
// so the true period is within a few hundred ppm of nominal: a slope from few
// or scattered edges is pulled toward nominal (prior 1.5 samples, 250 ppm),
// weighted by the edges' spread and their residual jitter.
struct LineClock {
    void reset(double at) { *this = LineClock{at}; }
    void add(int line, double at) {
        const double y = at - base;
        ++count;
        sx += line;
        sy += y;
        sxx += double(line) * line;
        sxy += line * y;
        syy += y * y;
        last = line;
    }
    double period() const {
        const double spread = sxx - sx * sx / count, covariance = sxy - sx * sy / count;
        if (spread <= 0) return nominalLine;
        const double fit = covariance / spread;
        const double residual = std::max(0.0, syy - sy * sy / count - fit * covariance);
        const double jitter = count > 2 ? std::max(1.0, residual / (count - 2)) : 625.0;
        const double weight = spread / (spread + jitter / (1.5 * 1.5));
        return nominalLine + weight * (fit - nominalLine);
    }
    double edge(int line) const { return base + sy / count + (line - sx / count) * period(); }
    double base = 0, sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0;
    int count = 1, last = 0; // the edge at base is line 0
};

class Fax final : public Decoder {
public:
    Fax(bool reverse, Sink sink) : polarity_(reverse ? -1.f : 1.f), sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (!samples_) origin_ = tick;
        for (const float sample : pcm) {
            const float dev = demod_.push(sample) * polarity_;
            if (samples_ >= filterDelay) addSample(dev, sample * sample, demod_.power);
            ++samples_;
        }
    }

    void finish() override {
        // Zero-pad just the FIR lookahead. These values correspond to real
        // input positions, never to an additional scanline beyond EOF.
        for (int i = 0; i < filterDelay && samples_ >= filterDelay; ++i) {
            const float dev = demod_.push(0) * polarity_;
            addSample(dev, 0, demod_.power);
        }
        if (blockUsed_ && !held_)
            raster(blockUsed_, blockHasSignal());
        // An estimated scanline boundary within one input sample of EOF
        // represents the last recovered row, not another partial scanline.
        const double end = double(blockStart_ + blockUsed_) + 1;
        if (state_ != State::Search && end >= rowEnd_) endLine();
        drain(candidateLength_ >= 5 ? std::min(end, double(aptStart_ + blockSize)) : end);
        close(false);
    }

private:
    enum class State { Search, Phase, Picture };
    enum class Level { Unknown, White, Black };
    struct Row {
        double end = 0;
        std::array<uint8_t, width> gray{};
    };

    void addSample(float dev, float audio, float iq) {
        block_[blockUsed_++] = dev;
        const float x = std::clamp(dev, -2.f, 2.f);
        startBin_.add(x);
        stopBin_.add(x);
        sum_ += x;
        sumSq_ += x * x;
        audioPower_ += audio;
        iqPower_ += iq;
        if (blockUsed_ == blockSize) {
            processBlock();
            blockStart_ += blockSize;
            blockUsed_ = 0;
            sum_ = sumSq_ = audioPower_ = iqPower_ = 0;
            startBin_.clear();
            stopBin_.clear();
        }
    }

    bool blockHasSignal() const {
        return iqPower_ > 48 * 48 * blockUsed_ && iqPower_ > 0.28f * audioPower_;
    }

    int aptTone() const {
        const float acPower = sumSq_ - sum_ * sum_ / blockSize;
        const float start = startBin_.energy(), stop = stopBin_.energy();
        const float peak = std::max(start, stop);
        // Require both significant deviation and coherent periodic modulation;
        // an unmodulated 1900 Hz tone, DC offset or noise isn't an APT signal.
        if (std::abs(sum_) > 0.4f * blockSize || peak < 0.13f * blockSize * blockSize ||
            2 * peak < 0.6f * blockSize * acPower) return 0;
        return start > stop ? 300 : 450;
    }

    void processBlock() {
        const bool signal = blockHasSignal();
        const int apt = signal ? aptTone() : 0;
        if (held_) {
            if (apt == held_) return;
            if (held_ == 300) aptEnd_ = blockStart_;
            held_ = 0;
        }
        if (apt != candidate_) {
            candidate_ = apt;
            candidateLength_ = 0;
            aptStart_ = blockStart_;
        }
        if (apt && ++candidateLength_ == aptBlocks) {
            drain(aptStart_ + blockSize);
            close(apt == 450);
            held_ = apt;
            candidate_ = candidateLength_ = 0;
            aptEnd_ = -1;
            return;
        }
        raster(blockSize, signal);
        // Keep a row back until the next block rules out a stop beginning
        // near its end. Suspected control signals hold only a few rows more.
        drain(apt ? aptStart_ : blockStart_);
    }

    void raster(int size, bool signal) {
        if (!signal) {
            level_ = Level::Unknown;
            lastRise_ = lastFall_ = lastZero_ = -1;
            previousDev_ = 0;
            edgeSum_ = 0;
            edgeHistory_.fill(0);
            runLength_ = 0;
            if (state_ == State::Search) return;
        }
        for (int i = 0; i < size; ++i) {
            const double at = double(blockStart_ + i);
            if (state_ != State::Search && at >= rowEnd_) endLine();
            const float dev = block_[i];
            if (signal && state_ != State::Picture) observeLevel(at, dev);
            if (state_ == State::Search || at < rowStart_) continue;
            const double column = (at - rowStart_) * pixelsPerTick_;
            pixelTo(std::min(int(column), width - 1));
            if (signal) {
                pixelSum_ += std::clamp(dev, -1.f, 1.f);
                ++pixelSamples_;
                ++rowGood_;
            }
            if (signal && state_ == State::Phase) {
                // The averaged deviation, aligned to this sample.
                const double elapsed = at - rowStart_;
                const double whiteEnd = (rowEnd_ - rowStart_) * duty_;
                if ((elapsed > 14 && elapsed < whiteEnd - 14 && smoothDev_ < 0.5f) ||
                    (elapsed > whiteEnd + 14 && at < rowEnd_ - 14 && smoothDev_ > -0.5f)) ++phaseErrors_;
            }
        }
    }

    void observeLevel(double at, float raw) {
        edgeSum_ += raw - edgeHistory_[edgeHead_];
        edgeHistory_[edgeHead_] = raw;
        edgeHead_ = (edgeHead_ + 1) % edgeAverage;
        const float dev = edgeSum_ / edgeAverage;
        smoothDev_ = dev;
        at -= (edgeAverage - 1) * 0.5;
        if (previousDev_ <= 0 && dev > 0)
            lastZero_ = at - dev / (dev - previousDev_);
        previousDev_ = dev;
        const Level seen = dev < -0.42f ? Level::Black : dev > 0.42f ? Level::White : Level::Unknown;
        // A level counts only if held without interruption.
        if (seen == Level::Unknown || seen == level_) { runLength_ = 0; return; }
        if (!runLength_ || seen != runLevel_) {
            runLevel_ = seen;
            runStart_ = at;
            runZero_ = lastZero_;
            runLength_ = 0;
        }
        if (++runLength_ < edgeHold) return;
        runLength_ = 0;
        if (seen == Level::Black) {
            if (level_ == Level::White) lastFall_ = runStart_;
            level_ = Level::Black;
            return;
        }
        const double rise = runZero_ >= runStart_ - 12 ? runZero_ : runStart_;
        if (state_ == State::Search) acquire(rise);
        if (state_ == State::Phase && std::abs(rise - rowStart_) <= 35 &&
            (rowRise_ < 0 || std::abs(rise - rowStart_) < std::abs(rowRise_ - rowStart_)))
            rowRise_ = rise;
        lastRise_ = rise;
        level_ = Level::White;
    }

    void acquire(double rise) {
        const double period = rise - lastRise_;
        const double fraction = (lastFall_ - lastRise_) / period;
        const double duty = fraction >= 0.03 && fraction <= 0.07 ? 0.05 :
                            fraction >= 0.47 && fraction <= 0.53 ? 0.5 : 0;
        if (lastRise_ < 0 || std::abs(period - nominalLine) > 60 || !duty) {
            clock_.reset(rise);
            return;
        }
        if (clock_.count == 1 || duty != duty_) clock_.reset(lastRise_);
        duty_ = duty;
        clock_.add(clock_.count, rise);
        if (clock_.count < 4) return;
        line_ = clock_.count - 1;
        phaseLimit_ = -1;
        if (aptEnd_ >= 0) {
            // A standard sequence has exactly 60 phasing lines. This also
            // keeps a legitimate first picture line identical to phasing.
            const double p = clock_.period();
            const double offset = (clock_.edge(0) - aptEnd_) / p;
            const int skipped = int(std::round(offset));
            if (skipped >= 0 && skipped < phaseLines && std::abs(offset - skipped) * p < 2 * blockSize)
                phaseLimit_ = phaseLines - skipped;
        }
        state_ = State::Phase;
        beginLine();
    }

    void beginLine() {
        rowStart_ = clock_.edge(line_);
        rowEnd_ = clock_.edge(line_ + 1);
        pixelsPerTick_ = width / (rowEnd_ - rowStart_);
        rowRise_ = std::abs(lastRise_ - rowStart_) <= 35 ? lastRise_ : -1;
        rowGood_ = phaseErrors_ = column_ = pixelSamples_ = 0;
        lastPixel_ = 255;
        pixelSum_ = 0;
    }

    Row& stagingRow() { return pending_[(first_ + pendingCount_) % pending_.size()]; }

    void pixelTo(int column) {
        if (column_ == column) return;
        if (pixelSamples_)
            lastPixel_ = uint8_t(std::lround((1 + pixelSum_ / pixelSamples_) * 127.5f));
        auto& gray = stagingRow().gray;
        std::fill(gray.begin() + column_, gray.begin() + column, lastPixel_);
        column_ = column;
        pixelSum_ = 0;
        pixelSamples_ = 0;
    }

    void endLine() {
        if (rowGood_ < 0.75 * (rowEnd_ - rowStart_)) {
            drain(candidate_ ? aptStart_ : rowStart_);
            close(false);
            return;
        }
        const bool phase = state_ == State::Phase && line_ != phaseLimit_ && phaseErrors_ < phaseErrorLimit;
        if (phase) {
            if (rowRise_ >= 0 && line_ > clock_.last) clock_.add(line_, rowRise_);
        } else {
            if (state_ == State::Phase) {
                image_.start = origin_ + int64_t(std::llround(rowStart_));
                state_ = State::Picture;
            }
            pixelTo(width);
            stagingRow().end = rowEnd_;
            ++pendingCount_;
        }
        ++line_;
        beginLine();
    }

    void drain(double through) {
        while (pendingCount_ && pending_[first_].end <= through) {
            if (image_.rows == maxRows) {
                close(false);
                return;
            }
            const std::size_t start = image_.rgb.size();
            const std::size_t size = start + 3 * width;
            if (image_.rgb.capacity() < size) {
                const int grow = std::max(8, image_.rows / 2);
                image_.rgb.reserve(std::size_t(std::min(maxRows, image_.rows + grow)) * 3 * width);
            }
            image_.rgb.resize(size);
            auto out = image_.rgb.data() + start;
            for (const uint8_t gray : pending_[first_].gray) {
                *out++ = gray;
                *out++ = gray;
                *out++ = gray;
            }
            first_ = (first_ + 1) % pending_.size();
            --pendingCount_;
            image_.height = ++image_.rows;
            if (image_.rows % 8 == 0 && sink_.image) sink_.image(image_);
        }
    }

    void close(bool complete) {
        if (image_.rows) {
            image_.complete = complete;
            if (sink_.image && (complete || image_.rows % 8 != 0)) sink_.image(image_);
            if (sink_.frame) {
                sink_.frame(std::move(image_));
                image_ = new_chart();
            }
        }
        image_.rows = image_.height = 0;
        image_.complete = false;
        image_.rgb.clear();
        first_ = pendingCount_ = 0;
        state_ = State::Search;
        level_ = Level::Unknown;
        lastRise_ = lastFall_ = lastZero_ = -1;
        previousDev_ = 0;
        aptEnd_ = -1;
    }

    float polarity_;
    Sink sink_;
    Discriminator demod_;
    int64_t origin_ = 0, samples_ = 0, blockStart_ = 0;
    std::array<float, blockSize> block_{};
    int blockUsed_ = 0;
    Goertzel startBin_{300}, stopBin_{450};
    float sum_ = 0, sumSq_ = 0, audioPower_ = 0, iqPower_ = 0;
    int candidate_ = 0, candidateLength_ = 0, held_ = 0;
    int64_t aptStart_ = 0, aptEnd_ = -1;
    State state_ = State::Search;
    Level level_ = Level::Unknown;
    double lastRise_ = -1, lastFall_ = -1, lastZero_ = -1;
    float previousDev_ = 0;
    std::array<float, edgeAverage> edgeHistory_{};
    float edgeSum_ = 0, smoothDev_ = 0;
    int edgeHead_ = 0, runLength_ = 0;
    Level runLevel_ = Level::Unknown;
    double runStart_ = 0, runZero_ = -1;
    LineClock clock_;
    double duty_ = 0, rowStart_ = 0, rowEnd_ = 0, rowRise_ = -1, pixelsPerTick_ = 0;
    int line_ = 0, phaseLimit_ = -1, rowGood_ = 0, phaseErrors_ = 0;
    int column_ = 0, pixelSamples_ = 0;
    float pixelSum_ = 0;
    uint8_t lastPixel_ = 255;
    std::array<Row, 5> pending_{}; // < 1.5 s APT decision plus one block of lookahead
    std::size_t first_ = 0, pendingCount_ = 0;
    static Image new_chart() { return {"WEFAX IOC 576 / 120 LPM", width, 0, 0, false, 0, {}}; }
    Image image_ = new_chart();
};
}

std::unique_ptr<Decoder> fax(Config config, Sink sink) {
    return std::make_unique<Fax>(config.reverse, std::move(sink));
}
} // namespace zdx::hf
