#include "wide.hpp"
#include <bit>
#include <utility>

namespace zdx::hf {
namespace {
// ITU-R M.584-2, Annex 1: Radio-paging code No. 1 (POCSAG).
// https://www.itu.int/rec/R-REC-M.584-2-199711-I/en
constexpr uint32_t sync = 0x7cd215d8;
constexpr uint32_t idle = 0x7a89c197;
constexpr uint32_t alternating = 0xaaaaaaaa;
constexpr int wordsPerBatch = 16;
constexpr int bitsPerWord = 32;
constexpr int bitsPerBatch = (wordsPerBatch + 1) * bitsPerWord;
constexpr int inputRate = 48000;

constexpr unsigned syndrome(uint32_t word) {
    uint32_t remainder = word >> 1;
    for (int bit = 30; bit >= 10; --bit)
        if (remainder & (uint32_t{1} << bit)) remainder ^= uint32_t{0x769} << (bit - 10);
    return remainder | ((std::popcount(word) & 1u) << 10);
}

// The extended BCH code has minimum distance six. Each one- or two-bit
// error therefore has a distinct syndrome, including errors in overall parity.
constexpr auto corrections = [] {
    std::array<uint16_t, 2048> table{};
    std::array<unsigned, 32> single{};
    for (unsigned i = 0; i < single.size(); ++i) {
        single[i] = syndrome(uint32_t{1} << i);
        table[single[i]] = uint16_t(1 + i + 32 * i);
        for (unsigned j = 0; j < i; ++j)
            table[single[i] ^ single[j]] = uint16_t(1 + i + 32 * j);
    }
    return table;
}();

std::optional<uint32_t> decodeWord(uint32_t word, uint32_t weak) {
    uint32_t flips = 0;
    if (const auto s = syndrome(word)) {
        const unsigned entry = corrections[s];
        if (!entry) return std::nullopt;
        const unsigned pair = entry - 1;
        flips = (uint32_t{1} << (pair % 32)) | (uint32_t{1} << (pair / 32));
    }
    if (std::popcount(flips | weak) > 2) return std::nullopt;
    return word ^ flips;
}

class Lane {
public:
    explicit Lane(int baud) : baud_(baud) {}

    void reset() {
        phase_ = seen_ = probe_ = inWord_ = 0;
        bits_ = weak_ = 0;
        aligned_ = active_ = false;
        pending_.reset();
    }

    void sample(bool high, bool edge, bool reliable, int64_t tick, const Sink& sink) {
        // Sample at the eye center; discriminator crossings are half a bit
        // away. A fractional accumulator also handles 93.75 samples at 512.
        phase_ += baud_;
        const bool center = phase_ >= inputRate;
        if (center) phase_ -= inputRate;
        if (edge) phase_ += (inputRate / 2 - phase_) / 4;
        if (!center) return;

        bits_ = (bits_ << 1) | high;
        weak_ = (weak_ << 1) | !reliable;
        if (seen_ < 64) ++seen_;
        if (!aligned_) {
            acquire();
            return;
        }
        if (inWord_++ == 0) wordTick_ = tick;
        if (inWord_ != bitsPerWord) return;
        inWord_ = 0;
        const uint32_t word = uint32_t(bits_) ^ polarity_;
        const uint32_t weak = uint32_t(weak_);
        if (slot_ == wordsPerBatch) {
            const bool valid = std::popcount((word ^ sync) | weak) <= 2;
            confirm(sink, valid);
            if (valid) {
                slot_ = 0;
            } else {
                active_ = aligned_ = false;
                acquire();
            }
            return;
        }
        data(word, weak, sink);
        ++slot_;
    }

private:
    void acquire() {
        const bool second = probe_ > 0 && --probe_ == 0;
        if (seen_ < bitsPerWord) return;
        const auto word = uint32_t(bits_);
        const auto weak = uint32_t(weak_);
        const uint32_t polarity = std::popcount(word ^ sync) > 16 ? ~uint32_t{} : 0;
        const int distance = std::popcount((word ^ sync ^ polarity) | weak);
        if (distance > 2) return;

        const uint32_t prev = uint32_t(bits_ >> bitsPerWord);
        const uint32_t prevWeak = uint32_t(weak_ >> bitsPerWord);
        const bool preamble = seen_ == 64 &&
            (std::popcount((prev ^ alternating) | prevWeak) <= 3 ||
             std::popcount((prev ^ ~alternating) | prevWeak) <= 3);
        // Starting inside a burst requires two clean, batch-spaced syncs. No
        // address or payload in the unconfirmed batch is released.
        if (preamble || (second && distance == 0 && polarity == probePolarity_)) {
            aligned_ = true;
            polarity_ = polarity;
            slot_ = inWord_ = probe_ = 0;
        } else if (distance == 0) {
            probe_ = bitsPerBatch;
            probePolarity_ = polarity;
        }
    }

    void data(uint32_t word, uint32_t weak, const Sink& sink) {
        const auto corrected = decodeWord(word, weak);
        if (!corrected || *corrected == sync) {
            confirm(sink, false);
            active_ = false;
            return;
        }
        if (*corrected & 0x80000000u) {
            confirm(sink, *corrected != ~uint32_t{});
            if (active_) payload((*corrected >> 11) & 0xfffffu);
            return;
        }
        if (*corrected == idle) {
            confirm(sink, true);
            report(sink);
            return;
        }
        const unsigned capcode = ((*corrected >> 13) << 3) | unsigned(slot_ / 2);
        // Ordinary capcodes start at 8. In particular, a dead discriminator
        // must not act as an all-zero BCH-valid address (and page terminator).
        confirm(sink, capcode >= 8);
        if (capcode < 8) {
            active_ = false;
            return;
        }
        // A truncated word followed by a flat squelch tail can miscorrect to
        // a different address. Require a following word or sync to corroborate
        // a repaired address that would otherwise close the previous page.
        report(sink, word != *corrected || weak != 0);
        active_ = true;
        addressTick_ = wordTick_;
        capcode_ = capcode;
        function_ = (*corrected >> 11) & 3;
        size_ = charBits_ = character_ = 0;
        hasPayload_ = padding_ = false;
    }

    void payload(uint32_t bits) {
        hasPayload_ = true;
        if (function_ != 0 && function_ != 3) {
            active_ = false; // no interpretation of nonstandard data functions
            return;
        }
        const unsigned width = function_ == 0 ? 4 : 7;
        for (int bit = 19; bit >= 0 && active_; --bit) {
            character_ |= ((bits >> bit) & 1u) << charBits_;
            if (++charBits_ == width) {
                character(character_);
                character_ = charBits_ = 0;
            }
        }
    }

    void character(unsigned value) {
        char c;
        if (function_ == 0) {
            // Table 3: ITU M.584-2 does not assign a character to 0xA.
            if (value == 10) {
                active_ = false;
                return;
            }
            constexpr std::string_view bcd = "0123456789?U -][";
            c = bcd[value];
        } else {
            if (value == 0 || value == 3 || value == 4 || value == 25) { // NUL, ETX, EOT, EM
                padding_ = true;
                return;
            }
            if (padding_ || value == 127 || (value < 32 && value != 9 && value != 10 && value != 13)) {
                active_ = false;
                return;
            }
            c = char(value);
        }
        if (size_ == text_.size()) active_ = false;
        else text_[size_++] = c;
    }

    void confirm(const Sink& sink, bool valid) {
        if (pending_) {
            if (valid) sink.report(std::move(*pending_));
            pending_.reset();
        }
    }

    void report(const Sink& sink, bool defer = false) {
        if (!active_) return;
        active_ = false;
        if (function_ == 0) {
            while (size_ && text_[size_ - 1] == ' ') --size_;
        }
        // A final incomplete IA5 character can only be zero padding.
        if (hasPayload_ && (!size_ || character_ != 0)) return;

        auto text = std::to_string(baud_) + " bps capcode " + std::to_string(capcode_) +
                    " function " + std::to_string(function_);
        if (hasPayload_) {
            text += ": ";
            text.append(text_.data(), size_);
        } else {
            text += " (tone only)";
        }
        Report page{addressTick_ / 4, "POCSAG", std::move(text), std::nullopt};
        if (defer) pending_ = std::move(page);
        else sink.report(std::move(page));
    }

    const int baud_;
    int phase_ = 0, seen_ = 0, probe_ = 0, inWord_ = 0, slot_ = 0;
    uint64_t bits_ = 0, weak_ = 0;
    uint32_t polarity_ = 0, probePolarity_ = 0;
    bool aligned_ = false, active_ = false, hasPayload_ = false, padding_ = false;
    int64_t wordTick_ = 0, addressTick_ = 0;
    unsigned capcode_ = 0, function_ = 0, charBits_ = 0, character_ = 0;
    size_t size_ = 0;
    std::array<char, 1024> text_{};
    std::optional<Report> pending_;
};

class Pocsag final : public Decoder {
public:
    explicit Pocsag(Sink sink) : sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (pcm.empty() || !sink_.report) return;
        if (!nextTick_ || tick != *nextTick_) {
            finish();
            level_ = low_ = high_ = int(pcm.front()) * 256;
        }
        for (int16_t sample : pcm) {
            // A short low-pass removes narrow impulses. Track both FSK rails
            // with a fast attack and slow release so long runs preserve DC.
            level_ += (int(sample) * 256 - level_) / 2;
            low_ += (level_ - low_) / (level_ < low_ ? 4 : 4096);
            high_ += (level_ - high_) / (level_ > high_ ? 4 : 4096);
            const int midpoint = (low_ + high_) / 2;
            const int margin = (high_ - low_) / 16;
            const bool old = sliced_;
            if (level_ > midpoint + margin) sliced_ = true;
            else if (level_ < midpoint - margin) sliced_ = false;
            const bool reliable = margin >= 256 && (level_ > midpoint + margin || level_ < midpoint - margin);
            for (auto& lane : lanes_) lane.sample(sliced_, old != sliced_, reliable, tick, sink_);
            ++tick;
        }
        nextTick_ = tick;
    }

    void finish() override {
        for (auto& lane : lanes_) lane.reset();
        nextTick_.reset();
        sliced_ = false;
    }

private:
    Sink sink_;
    std::array<Lane, 3> lanes_{Lane(512), Lane(1200), Lane(2400)};
    std::optional<int64_t> nextTick_;
    int level_ = 0, low_ = 0, high_ = 0;
    bool sliced_ = false;
};
} // namespace

std::unique_ptr<Decoder> pocsag(Config, Sink sink) {
    return std::make_unique<Pocsag>(std::move(sink));
}
} // namespace zdx::hf
