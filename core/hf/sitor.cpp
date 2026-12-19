#include "core/hf/hf.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <numbers>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace zdx::hf {
namespace {
constexpr int bit_samples = sample_rate / 100;
constexpr int symbol_bits = 7;
constexpr int hop = 8;
constexpr int window = 96;
constexpr float min_confidence = 0.12f;
constexpr int alpha = 0x0f, repeat = 0x66, idle = 1;
constexpr int letters_shift = 0x5a, figures_shift = 0x36, blank = 0x6a;
constexpr size_t text_limit = 8192;

// ITU-R M.476-5, Annex 1 Tables 1 and 2: first emitted element in
// the low bit; a B (higher frequency) sets that bit.
constexpr auto alphabet = [] {
    std::array<std::array<char, 2>, 128> out{};
    constexpr std::array codes{0x47, 0x72, 0x1d, 0x53, 0x56, 0x1b, 0x35, 0x69, 0x4d,
                               0x17, 0x1e, 0x65, 0x39, 0x59, 0x71, 0x2d, 0x2e, 0x55,
                               0x4b, 0x74, 0x4e, 0x3c, 0x27, 0x3a, 0x2b, 0x63};
    constexpr char figures[] = "-?:\0" "3\0\0\0" "8\a().,9014'57=2/6+";
    for (size_t i = 0; i < codes.size(); ++i)
        out[codes[i]] = {static_cast<char>('A' + i), figures[i]};
    out[0x78] = {'\r', '\r'};
    out[0x6c] = {'\n', '\n'};
    out[0x5c] = {' ', ' '};
    return out;
}();

class Correlator {
public:
    Correlator(int center, bool reverse) {
        constexpr int half_shift = 85;
        if (center <= half_shift || center >= sample_rate / 2 - half_shift)
            throw std::invalid_argument("SITOR-B center must keep both tones between DC and Nyquist");
        for (size_t i = 0; i < rotations_.size() / 2; ++i) {
            const int offset = std::clamp(45 * (static_cast<int>(i) - 1), half_shift + 1 - center,
                                          sample_rate / 2 - half_shift - 1 - center);
            const auto rotation = [=](int shift) {
                return std::polar(1.0, 2 * std::numbers::pi * (center + offset + shift) / sample_rate);
            };
            rotations_[2 * i] = rotation(reverse ? -half_shift : half_shift);
            rotations_[2 * i + 1] = rotation(reverse ? half_shift : -half_shift);
        }
        reset();
    }

    void reset() {
        phase_.fill(1);
        history_ = {};
        block_ = total_ = {};
        oldest_ = 0;
    }

    std::optional<float> push(double value, int64_t samples) {
        block_.energy += value * value;
        for (size_t i = 0; i < phase_.size(); ++i) {
            block_.tones[i] += value * phase_[i];
            phase_[i] *= rotations_[i];
        }
        if (samples % hop != 0) return {};

        auto& oldest = history_[oldest_];
        total_.energy += block_.energy - oldest.energy;
        for (size_t i = 0; i < phase_.size(); ++i)
            total_.tones[i] += block_.tones[i] - oldest.tones[i];
        oldest = std::exchange(block_, {});
        oldest_ = (oldest_ + 1) % history_.size();
        if (samples < window) return {};
        if (total_.energy < window * 16.0 * 16) return 0;

        // Pick the best common frequency offset, comparing both tones at it.
        double peak = 0, difference = 0;
        for (size_t i = 0; i < total_.tones.size(); i += 2) {
            const double mark = std::norm(total_.tones[i]), space = std::norm(total_.tones[i + 1]);
            const double strongest = std::max(mark, space);
            if (strongest > peak) {
                peak = strongest;
                difference = mark - space;
            }
        }
        return static_cast<float>(2 * difference / (window * total_.energy));
    }

private:
    using Tones = std::array<std::complex<double>, 6>;
    struct Block { Tones tones{}; double energy = 0; };
    Tones rotations_, phase_;
    Block block_, total_;
    std::array<Block, window / hop> history_{};
    size_t oldest_ = 0;
};

constexpr int phasing_bits = 3 * symbol_bits;
constexpr uint32_t phasing_mask = (1u << phasing_bits) - 1;
constexpr uint32_t rx_phasing = alpha | (repeat << symbol_bits) | (alpha << (2 * symbol_bits));
constexpr uint32_t dx_phasing = repeat | (alpha << symbol_bits) | (repeat << (2 * symbol_bits));
struct PhaseProbe {
    uint32_t bits = 0, erasures = phasing_mask;
    std::array<float, phasing_bits> quality{};
    unsigned cursor = 0;
    float sum = 0;

    void update(float soft) {
        bits = (bits >> 1) | ((soft > 0) << (phasing_bits - 1));
        const float confidence = std::abs(soft);
        erasures = (erasures >> 1) | ((confidence < min_confidence) << (phasing_bits - 1));
        sum += confidence - std::exchange(quality[cursor], confidence);
        cursor = (cursor + 1) % phasing_bits;
    }
};

class Sitor final : public Decoder {
public:
    Sitor(Config config, Sink sink)
        : sink_(std::move(sink)), correlator_(config.tone ? config.tone : 1700, config.reverse),
          navtex_(config.kind == Kind::Navtex) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (pcm.empty()) return;
        if (samples_ != 0 && tick != epoch_ + samples_) {
            finish();
            correlator_.reset();
            samples_ = 0;
        }
        if (samples_ == 0) epoch_ = tick;
        for (auto value : pcm) {
            if (const auto soft = correlator_.push(value, ++samples_))
                sample(samples_ - window / 2, *soft);
        }
    }

    void finish() override {
        if (!text_.empty() || (navtex_ && line_.starts_with("ZCZC")))
            status(navtex_ ? "NAVTEX: incomplete bulletin" : "SITOR-B: incomplete text block");
        reset_lock();
    }

private:
    struct Acquisition { int64_t center; float quality; bool dx_next; };

    void sample(int64_t center, float soft) {
        if (!locked_) {
            acquire(center, soft);
        } else {
            // Pull the clock gently toward qualified transitions. This keeps
            // the phasing-derived bit centers through long broadcasts.
            if ((previous_ < 0 && soft >= 0) || (previous_ > 0 && soft <= 0)) {
                const double edge = center - hop + hop * previous_ / (previous_ - soft);
                const double error = std::remainder(edge - next_bit_ + bit_samples * 0.5, bit_samples);
                if (std::abs(error) < bit_samples * 0.25 &&
                    std::max(std::abs(previous_), std::abs(soft)) >= min_confidence)
                    next_bit_ += error * 0.12;
            }
            if (center >= next_bit_) {
                const double time = next_bit_;
                const float value = soft + (previous_ - soft) * std::clamp((center - time) / hop, 0., 1.);
                next_bit_ += bit_samples;
                word_ = (word_ >> 1) | ((value > 0) << (symbol_bits - 1));
                erased_ |= std::abs(value) < min_confidence;
                if (++word_bits_ == symbol_bits) {
                    word_bits_ = 0;
                    const unsigned code = std::exchange(word_, 0);
                    const bool bad = std::exchange(erased_, false) || std::popcount(code) != 4;
                    symbol(bad ? 0 : code, epoch_ + std::llround(time));
                }
            }
        }
        previous_ = soft;
    }

    void acquire(int64_t center, float soft) {
        // The 100-baud period is an exact multiple of the probe hop. Look
        // for the specified three phasing symbols at all possible bit-center
        // phases, then select the strongest across a single bit period.
        auto& probe = probes_[center / hop % probes_.size()];
        probe.update(soft);
        if (!probe.erasures && (probe.bits == rx_phasing || probe.bits == dx_phasing)) {
            if (!candidate_) deadline_ = center + bit_samples - hop;
            if (!candidate_ || probe.sum > candidate_->quality)
                candidate_ = Acquisition{center, probe.sum, probe.bits == rx_phasing};
        }
        if (!candidate_ || center < deadline_) return;
        locked_ = true;
        dx_next_ = candidate_->dx_next;
        next_bit_ = candidate_->center + bit_samples;
        dx_.fill(repeat);
        dx_slot_ = run_alpha_ = bad_pairs_ = word_ = word_bits_ = 0;
        erased_ = false;
        candidate_.reset();
    }

    void symbol(int code, int64_t tick) {
        if (std::exchange(dx_next_, !dx_next_)) {
            dx_[dx_slot_] = code;
            // M.476 §3.2.7: the last message RX has arrived by the third
            // consecutive alpha in DX. An EOF without it is not a delimiter.
            run_alpha_ = code == alpha ? run_alpha_ + 1 : 0;
            if (run_alpha_ == 3) {
                boundary();
                reset_lock();
            }
            return;
        }
        dx_slot_ = (dx_slot_ + 1) % dx_.size();
        const int dx = dx_[dx_slot_] == repeat || dx_[dx_slot_] == alpha ? idle : dx_[dx_slot_];
        const int rx = code == alpha ? idle : code;
        // A 4-of-7 word detects single-bit errors, not all multi-bit errors.
        // Never guess between different valid words or use an erased idle
        // counterpart by itself to claim the end of a block.
        if ((dx && rx && dx != rx) || (!dx && !rx) ||
            ((dx == idle || rx == idle) && dx != rx && (!text_.empty() || !line_.empty()))) {
            if (bad_pairs_++ == 0) {
                status(navtex_ ? "NAVTEX: uncorrectable symbol pair" : "SITOR-B: uncorrectable symbol pair");
                discard();
            }
            if (bad_pairs_ == 4) reset_lock();
            return;
        }
        bad_pairs_ = 0;
        const int recovered = dx ? dx : rx;
        if (dx == idle && rx == idle) boundary();
        if (recovered != idle) {
            // RX starts five symbols after DX; the sample is the RX word's
            // last bit center. Timestamp the start of the original text.
            character(recovered, tick - (6 * symbol_bits * bit_samples - bit_samples / 2));
        }
    }

    void character(int code, int64_t tick) {
        if (code == letters_shift || code == figures_shift) {
            figures_ = code == figures_shift;
            return;
        }
        if (code == blank || (figures_ && (code == 0x17 || code == 0x53))) return; // tape, BEL, WRU
        const char c = alphabet[code][figures_];
        if (!c) {
            if (!skip_line_ && !broken_raw_)
                status(navtex_ ? "NAVTEX: unsupported character" : "SITOR-B: unsupported character");
            discard();
            return;
        }
        if (c == '\n' && std::exchange(was_cr_, false)) return;
        was_cr_ = c == '\r';
        const bool newline = c == '\r' || c == '\n';
        if (navtex_) {
            if (newline) {
                if (!skip_line_) nav_line();
                line_.clear();
                skip_line_ = false;
            } else if (!skip_line_) {
                if (text_.size() + line_.size() >= text_limit) {
                    status("NAVTEX: bulletin too long");
                    discard();
                } else {
                    if (line_.empty()) line_start_ = tick;
                    line_ += c;
                }
            }
        } else if (!broken_raw_ && (!text_.empty() || (!newline && c != ' '))) {
            if (text_.size() >= text_limit) {
                status("SITOR-B: text block too long");
                discard();
            } else {
                if (text_.empty()) start_ = tick;
                text_ += newline ? '\n' : c;
            }
        }
    }

    void nav_line() {
        // ITU-R M.540-2 Annex II and IMO MSC.1/Circ.1403/Rev.2 §7.
        const auto letter = [](char c) { return c >= 'A' && c <= 'Z'; };
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        if (line_.starts_with("ZCZC")) {
            if (!text_.empty()) status("NAVTEX: incomplete bulletin before new header");
            text_.clear();
            body_ = false;
            if (line_.size() == 9 && line_[4] == ' ' && letter(line_[5]) && letter(line_[6]) &&
                digit(line_[7]) && digit(line_[8])) {
                text_ = line_;
                start_ = line_start_;
            } else {
                status("NAVTEX: malformed bulletin header");
            }
        } else if (!text_.empty()) {
            if (line_ == "NNNN") {
                if (body_) {
                    text_ += "\nNNNN";
                    if (!duplicate()) emit("NAVTEX");
                } else {
                    status("NAVTEX: empty bulletin");
                }
                text_.clear();
                body_ = false;
            } else if (text_.size() + line_.size() == text_limit) {
                status("NAVTEX: bulletin too long");
                discard();
            } else {
                text_ += '\n';
                text_ += line_;
                body_ |= line_.find_first_not_of(' ') != std::string::npos;
            }
        }
    }

    bool duplicate() {
        const int serial = (text_[7] - '0') * 10 + text_[8] - '0';
        if (serial == 0) return false;
        const int key = ((text_[5] - 'A') * 26 + text_[6] - 'A') * 100 + serial;
        const auto [it, inserted] = seen_.try_emplace(key, start_);
        if (inserted) return false;
        constexpr int64_t retention = int64_t{72} * 3600 * sample_rate;
        if (start_ >= it->second && uint64_t(start_) - uint64_t(it->second) < retention) return true;
        it->second = start_;
        return false;
    }

    void boundary() {
        if (navtex_) {
            if (!skip_line_ && line_ == "NNNN") nav_line();
            if (!text_.empty() || line_.starts_with("ZCZC")) status("NAVTEX: incomplete bulletin");
        } else if (!broken_raw_ && !text_.empty()) {
            text_.resize(text_.find_last_not_of(" \n") + 1);
            if (!text_.empty()) emit("SITOR-B");
        }
        clear_block();
    }

    void discard() {
        text_.clear();
        line_.clear();
        body_ = false;
        was_cr_ = false;
        skip_line_ = navtex_;
        broken_raw_ = !navtex_;
    }

    void clear_block() {
        text_.clear();
        line_.clear();
        body_ = was_cr_ = skip_line_ = broken_raw_ = figures_ = false;
    }

    void reset_lock() {
        locked_ = false;
        probes_ = {};
        candidate_.reset();
        clear_block();
    }

    void emit(const char* protocol) {
        if (sink_.report) sink_.report({start_, protocol, std::move(text_), std::nullopt});
    }
    void status(std::string_view message) const { if (sink_.status) sink_.status(message); }

    Sink sink_;
    Correlator correlator_;
    bool navtex_;
    int64_t epoch_ = 0, samples_ = 0, deadline_ = 0, start_ = 0, line_start_ = 0;
    std::array<PhaseProbe, bit_samples / hop> probes_{};
    std::optional<Acquisition> candidate_;
    double next_bit_ = 0;
    float previous_ = 0;
    std::array<int, 3> dx_{};
    unsigned dx_slot_ = 0, run_alpha_ = 0, bad_pairs_ = 0, word_ = 0, word_bits_ = 0;
    bool locked_ = false, dx_next_ = false, erased_ = false;
    bool figures_ = false, body_ = false, was_cr_ = false, skip_line_ = false, broken_raw_ = false;
    std::string text_, line_;
    // Sparse, bounded by the finite station/subject/serial key space.
    std::unordered_map<int, int64_t> seen_;
};
} // namespace

std::unique_ptr<Decoder> sitor(Config config, Sink sink) {
    return std::make_unique<Sitor>(config, std::move(sink));
}
} // namespace zdx::hf
