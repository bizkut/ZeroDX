#include "core/hf/hf.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <utility>

namespace zdx::hf {
namespace {
constexpr int default_mark = 2125;
constexpr int hop = 8;
constexpr int window = 160;
constexpr int mark_hold = 7 * hop;
constexpr double coherence = 0.05;
constexpr unsigned first_stop = 6; // one start and five data bits
constexpr unsigned decision_count = first_stop + 2;
constexpr std::array<int, 3> tuning{-32, 0, 32};

// ITU-T S.1, indexed with the first transmitted element in the low bit.
// Nonprinting controls and undefined national-use figures produce no text.
constexpr std::array<char, 32> letters{
    0,   'E', '\n', 'A', ' ', 'S', 'I', 'U',
    '\r', 'D', 'R', 'J',  'N', 'F', 'C', 'K',
    'T', 'Z', 'L',  'W', 'H', 'Y', 'P', 'Q',
    'O', 'B', 'G',  0,   'M', 'X', 'V', 0,
};
constexpr std::array<char, 32> figures{
    0,    '3', '\n', '-', ' ', '\'', '8', '7',
    '\r', 0,   '4',  0,   ',', 0,    ':', '(',
    '5',  '+', ')',  '2', 0,   '6',  '0', '1',
    '9',  '?', 0,    0,   '.', '/',  '=', 0,
};

// USTTY figures differ from international ITA2. In particular, 0x0b is
// punctuation on American machines but BEL on international machines.
constexpr std::array<char, 32> us_figures{
    0,    '3', '\n', '-', ' ', 0,   '8', '7',
    '\r', '$', '4', '\'', ',', '!', ':', '(',
    '5',  '"', ')', '2',  '#', '6', '0', '1',
    '9',  '?', '&',  0,   '.', '/', ';', 0,
};

using Complex = std::complex<double>;
using Tones = std::array<Complex, 2 * tuning.size()>;

struct Correlations {
    Tones tones{};
    double energy = 0;
};

struct Reading {
    double difference;
    double score;
};

class Slicer {
public:
    explicit Slicer(Config config) {
        const bool marine = config.kind == Kind::MarineRtty;
        const int shift = marine ? 450 : 170;
        const int mark = marine ? (config.tone ? config.tone : 1000) + shift/2 :
                                  (config.tone ? config.tone : default_mark);
        if (mark <= shift || mark >= sample_rate / 2)
            throw std::invalid_argument("RTTY tones must fit between DC and Nyquist");
        for (size_t i = 0; i < tuning.size(); ++i) {
            const int offset = std::clamp(tuning[i], shift + 1 - mark, sample_rate / 2 - 1 - mark);
            const auto high = rotation(mark + offset);
            const auto low = rotation(mark + offset - shift);
            rotation_[2 * i] = config.reverse ? low : high;
            rotation_[2 * i + 1] = config.reverse ? high : low;
        }
        phase_.fill(1);
    }

    std::optional<Reading> push(int16_t pcm, int64_t samples) {
        const double value = pcm;
        block_.energy += value * value;
        for (size_t i = 0; i < phase_.size(); ++i) {
            block_.tones[i] += value * phase_[i];
            phase_[i] *= rotation_[i];
        }
        if (samples % hop != 0) return {};

        auto& oldest = blocks_[next_];
        total_.energy += block_.energy - oldest.energy;
        for (size_t i = 0; i < phase_.size(); ++i)
            total_.tones[i] += block_.tones[i] - oldest.tones[i];
        oldest = block_;
        block_ = {};
        next_ = (next_ + 1) % blocks_.size();
        if (samples < window) return {};

        if (total_.energy == 0) return Reading{0, 0};
        // Sample each tone near its configured frequency so a common tuning
        // error does not move the useful energy to a correlator null.
        double mark = 0, space = 0;
        for (size_t i = 0; i < tuning.size(); ++i) {
            mark = std::max(mark, std::norm(total_.tones[2 * i]));
            space = std::max(space, std::norm(total_.tones[2 * i + 1]));
        }
        const double diff = mark - space;
        return Reading{diff, 2 * diff / (window * total_.energy)};
    }

    void reset() {
        blocks_ = {};
        total_ = block_ = {};
        phase_.fill(1);
        next_ = 0;
    }

private:
    static Complex rotation(int hz) {
        return std::polar(1.0, 2 * std::numbers::pi * hz / sample_rate);
    }

    // A short, overlapping boxcar correlator tolerates mistuning while leaving
    // the center of each symbol clear of neighboring transitions.
    std::array<Correlations, window / hop> blocks_{};
    Correlations block_, total_;
    Tones rotation_, phase_;
    size_t next_ = 0;
};

struct Frame {
    double start;
    unsigned next = 0;
    unsigned code = 0;
    bool valid = true;
    double stop_power = 0;
    double quality = 0;
    Reading sum{};
    unsigned votes = 0;
};

class Rtty final : public Decoder {
public:
    Rtty(Config config, Sink sink)
        : sink_(std::move(sink)),
          slicer_(config), bit(config.kind == Kind::MarineRtty ? sample_rate / 50.0 : sample_rate * 11.0 / 500),
          short_stop_(config.short_stop), shifted_(config.us_tty ? us_figures : figures) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (pcm.empty()) return;
        if (samples_ == 0 || tick != epoch_ + samples_) {
            if (samples_ != 0) {
                finish();
                slicer_.reset();
                samples_ = 0;
                mark_time_ = -window;
                mark_run_ = 0;
                previous_ = 0;
                figure_case_ = false;
            }
            epoch_ = tick;
        }
        for (auto value : pcm) {
            if (const auto reading = slicer_.push(value, ++samples_)) sample(*reading);
        }
    }

    void finish() override {
        complete();
        frame_.reset();
    }

private:
    void sample(Reading reading) {
        const auto center = samples_ - window / 2;
        if (reading.score > coherence) {
            if (mark_run_ < mark_hold) mark_run_ += hop;
            if (mark_run_ == mark_hold) mark_time_ = center;
        } else {
            mark_run_ = 0;
        }

        if (frame_) {
            vote(*frame_, reading, center);
            complete();
        } else if (previous_ > 0 && reading.score <= 0 && center - mark_time_ <= bit / 3) {
            // Find the mark-to-space crossing on a centered detector clock;
            // each frame reacquires timing from its own start transition.
            frame_ = Frame{center - hop + hop * previous_ / (previous_ - reading.score)};
        }
        previous_ = reading.score;
    }

    double frame_bits() const { return short_stop_ ? 7.0 : 7.5; }

    void vote(Frame& frame, Reading reading, int64_t center) const {
        if (frame.next == decision_count) return;
        const double decision_bit = frame.next < first_stop ? frame.next + 0.5
                                  : frame.next == first_stop ? (short_stop_ ? 6.34 : 6.45)
                                  : frame_bits() - 0.45;
        const double delta = center - frame.start - decision_bit * bit;
        // Average probes near each symbol center so noise at any one probe
        // does not decide a bit. The wide spacing leaves transitions out.
        if (delta < -2.5 * hop) return;
        frame.sum.difference += reading.difference;
        frame.sum.score += reading.score;
        ++frame.votes;
        if (delta < 1.5 * hop) return;
        const double power = frame.sum.difference / frame.votes;
        const double score = frame.sum.score / frame.votes;
        frame.sum = {};
        frame.votes = 0;
        frame.quality += std::abs(score);

        if (frame.next == 0) {
            frame.valid &= score < -coherence;
        } else if (frame.next < first_stop) {
            frame.valid &= std::abs(score) > coherence * 0.7;
            if (score > 0) frame.code |= 1u << (frame.next - 1);
        } else {
            frame.valid &= score > coherence;
            if (frame.next == first_stop) frame.stop_power = power;
            // A normalized correlation alone can mistake the tail of
            // a short stop bit followed by silence for sustained mark.
            else frame.valid &= power > frame.stop_power * (short_stop_ ? 0.5 : 0.25);
        }
        ++frame.next;
    }

    void complete() {
        if (!frame_ || frame_->next != decision_count ||
            samples_ < frame_->start + frame_bits() * bit - bit / 16) return;
        // Allow a small edge-estimation error, but never extrapolate missing
        // audio at a gap or EOF. Neither unusable frames nor controls print.
        const auto start = frame_->start;
        const auto code = frame_->code;
        const bool valid = frame_->valid && frame_->quality >= decision_count * 0.08;
        frame_.reset();
        if (!valid) return;
        if (code == 27) figure_case_ = true;
        else if (code == 31) figure_case_ = false;
        else if (const char text = (figure_case_ ? shifted_ : letters)[code]; text && sink_.text)
            sink_.text(epoch_ + std::llround(start), std::string_view(&text, 1));
    }

    Sink sink_;
    Slicer slicer_;
    const double bit;
    const bool short_stop_;
    const std::array<char,32>& shifted_;
    std::optional<Frame> frame_;
    int64_t epoch_ = 0, samples_ = 0, mark_time_ = -window;
    int mark_run_ = 0;
    double previous_ = 0;
    bool figure_case_ = false;
};
} // namespace

std::unique_ptr<Decoder> rtty(Config config, Sink sink) {
    return std::make_unique<Rtty>(config, std::move(sink));
}
} // namespace zdx::hf
