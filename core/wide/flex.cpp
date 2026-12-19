#include "wide.hpp"
#include <algorithm>
#include <bit>
#include <bitset>
#include <cstdlib>

namespace zdx::hf {
namespace {
// ARIB RCR STD-43A, §§3.2–3.10 and Appendix A:
// https://www.arib.or.jp/english/html/overview/doc/1-STD-43_A-E1.pdf
// Scope: A1 (1600 bit/s, 2 levels), one phase, ordinary short/long
// addresses and complete, plain-text ALN pages. No time diversity, mixed
// vector types, enhanced character modes or cross-frame fragments.
constexpr int samplesPerSymbol = 48000 / 1600;
constexpr unsigned wordsPerBlock = 8, wordsPerPhase = 11 * wordsPerBlock;
constexpr uint32_t infoMask = 0x1fffff;
constexpr uint16_t syncA1Head = 0x78f3;
constexpr uint64_t syncA1Tail = 0x59395555870ca6c6ULL;
constexpr uint64_t sync2 = 0xaed845127bULL;
constexpr int syncA1Bits = 80; // A, B, inverted A (following BS1 dotting)

// Words are held in transmission order with the first wire bit at bit 31.
// Include even parity in the syndrome: a three-bit error cannot masquerade
// as a correctable two-bit error as it could with the unextended BCH code.
constexpr unsigned syndrome(uint32_t word) {
    uint32_t dividend = word >> 1;
    for (int shift = 20; shift >= 0; --shift) {
        if (dividend & (1U << (shift + 10))) dividend ^= 0x769U << shift;
    }
    return (dividend << 1) | (std::popcount(word) & 1);
}

constexpr auto corrections = [] {
    std::array<uint32_t, 2048> table{};
    for (unsigned i = 0; i < 32; ++i) {
        const uint32_t a = 1U << i;
        const unsigned s = syndrome(a);
        table[s] = a;
        for (unsigned j = 0; j < i; ++j) {
            const uint32_t b = 1U << j;
            table[s ^ syndrome(b)] = a | b;
        }
    }
    return table;
}();

bool unpack(uint32_t& word) {
    if (const auto s = syndrome(word)) {
        if (!corrections[s]) return false;
        word ^= corrections[s];
    }
    // FLEX information fields are transmitted least-significant bit first.
    uint32_t info = 0;
    for (unsigned bit = 0; bit < 21; ++bit) info |= ((word >> (31 - bit)) & 1U) << bit;
    word = info;
    return true;
}

bool checksum4(uint32_t word) {
    const unsigned sum = (word & 15) + ((word >> 4) & 15) + ((word >> 8) & 15) +
                         ((word >> 12) & 15) + ((word >> 16) & 15) + (word >> 20);
    return (sum & 15) == 15;
}

uint64_t longCapcode(uint32_t first, uint32_t second) {
    const bool second2 = second >= 0x1f7fff && second <= 0x1ffffe;
    const bool second3 = second >= 0x1e0001 && second <= 0x1e8000;
    const bool second4 = second >= 0x1e8001 && second <= 0x1f0000;
    if (first && first <= 0x8000) {
        if (second2) return 2068480 + first + 32768ULL * (infoMask - second);
        if (second3 || second4) return 2068480 + first + 32768ULL * (second - 1933312);
    } else if (first >= 0x1f7fff && first <= 0x1ffffe && second3) {
        const auto capcode = 2068479 + (first - 2064383) + 32768ULL * (second - 1867776);
        if (capcode >= 3223326721ULL && capcode <= 4297068542ULL) return capcode;
    }
    return 0;
}

unsigned octetSum(uint32_t word) {
    return (word & 255) + ((word >> 8) & 255) + (word >> 16);
}

unsigned character(std::span<const uint32_t> body, unsigned index) {
    return (body[index / 3] >> (7 * (index % 3))) & 127;
}

unsigned alphaLength(uint32_t header, std::span<const uint32_t> body) {
    // Only first (F = 3) and final (C = 0) fragments are self-contained.
    if ((header & 0x1c00) != 0x1800) return 0;
    unsigned fragmentSum = octetSum(header & ~0x3ffU);
    for (uint32_t word : body) fragmentSum += octetSum(word);
    if ((header & 0x3ff) != (~fragmentSum & 0x3ff)) return 0;

    const unsigned slots = unsigned(body.size()) * 3;
    unsigned signature = character(body, 0), length = 0;
    bool pad = false;
    for (unsigned i = 1; i < slots; ++i) {
        const unsigned c = character(body, i);
        signature += c;
        if (c == 3) { // Classic ALN fills unused slots in only the final word with ETX.
            if (i < slots - 2) return 0;
            pad = true;
        } else {
            if (pad || !((c >= 32 && c <= 126) || c == '\r' || c == '\n' || c == '\t')) return 0;
            ++length;
        }
    }
    return (signature & 127) == 127 ? length : 0;
}

struct Page {
    uint64_t capcode;
    unsigned body, length;
};

class Flex final : public Decoder {
public:
    explicit Flex(Sink sink) : sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (pcm.empty() || !sink_.report) return;
        if (!nextTick_ || tick != *nextTick_) {
            huntAgain();
            window_.fill(pcm.front());
            sum_ = low_ = high_ = int(pcm.front()) * samplesPerSymbol;
            cursor_ = 0;
        }
        for (int16_t sample : pcm) {
            sum_ += int(sample) - window_[cursor_];
            window_[cursor_] = sample;
            if (state_ == State::Hunt) hunt(tick);
            else if (tick == nextSymbol_) {
                nextSymbol_ += samplesPerSymbol;
                const int level = sum_ - center_;
                if (std::abs(level) < margin_) huntAgain();
                else symbol((level > 0) != inverted_);
            }
            if (++cursor_ == samplesPerSymbol) cursor_ = 0;
            ++tick;
        }
        nextTick_ = tick;
    }

    void finish() override {
        huntAgain();
        nextTick_.reset();
    }

private:
    enum class State { Hunt, Fiw, Sync2, Phase };
    struct Lane { uint64_t tail = 0; uint16_t head = 0; int lastLevel = 0; };
    struct Candidate { int64_t tick; int center, margin, strength; bool inverted; };

    void huntAgain() {
        state_ = State::Hunt;
        lanes_.fill({});
        huntSamples_ = 0;
        candidate_.reset();
    }

    void hunt(int64_t tick) {
        // Integrate over one symbol at each of the 30 possible sample phases.
        // Follow both rails during acquisition, then freeze the eye for data.
        low_ = sum_ < low_ ? sum_ : low_ + (sum_ - low_) / 4096;
        high_ = sum_ > high_ ? sum_ : high_ + (sum_ - high_) / 4096;
        const int center = (high_ + low_) / 2;
        const int level = sum_ - center;
        auto& lane = lanes_[cursor_];
        lane.head = uint16_t((unsigned(lane.head) << 1) | (lane.tail >> 63));
        lane.tail = (lane.tail << 1) | (level > 0);
        if (huntSamples_ < syncA1Bits * samplesPerSymbol) ++huntSamples_;
        if (huntSamples_ == syncA1Bits * samplesPerSymbol) {
            const bool normal = lane.tail == syncA1Tail && lane.head == syncA1Head;
            const bool inverse = lane.tail == ~syncA1Tail && lane.head == uint16_t(~syncA1Head);
            if (normal || inverse) {
                // The two final sync bits oppose each other. Their weaker
                // magnitude peaks near the best sampling phase on an open eye.
                const int strength = std::min(std::abs(level), std::abs(lane.lastLevel));
                const int margin = std::max(1, (high_ - low_) / 8);
                if (strength >= margin && (!candidate_ || strength > candidate_->strength)) {
                    if (!candidate_) lockAt_ = tick + samplesPerSymbol - 1;
                    candidate_ = Candidate{tick, center, margin, strength, inverse};
                }
            }
        }
        lane.lastLevel = level;
        if (candidate_ && tick == lockAt_) {
            const auto c = *candidate_;
            center_ = c.center;
            margin_ = c.margin;
            inverted_ = c.inverted;
            frameTick_ = c.tick - (syncA1Bits * samplesPerSymbol - 1); // first bit of A
            nextSymbol_ = c.tick + samplesPerSymbol;
            state_ = State::Fiw;
            count_ = serial_ = 0;
        }
    }

    void symbol(bool bit) {
        if (state_ == State::Fiw) {
            serial_ = (serial_ << 1) | bit;
            if (++count_ != 32) return;
            fiw_ = uint32_t(serial_);
            if (!unpack(fiw_) || !checksum4(fiw_) || (fiw_ & 0xf0) == 0xf0 || (fiw_ & 0x10000)) {
                huntAgain();
                return;
            }
            state_ = State::Sync2;
            count_ = serial_ = 0;
        } else if (state_ == State::Sync2) {
            serial_ = (serial_ << 1) | bit;
            if (++count_ != 40) return;
            if (serial_ != sync2) {
                huntAgain();
                return;
            }
            state_ = State::Phase;
            count_ = 0;
            words_.fill(0);
        } else {
            // Eleven blocks of eight codewords, transmitted one bit plane at a time.
            auto& word = words_[count_ / 256 * wordsPerBlock + count_ % wordsPerBlock];
            word = (word << 1) | bit;
            if (++count_ == wordsPerPhase * 32) {
                report();
                huntAgain();
            }
        }
    }

    void report() {
        for (auto& word : words_) if (!unpack(word)) return;
        if (!checksum4(words_[0])) return;
        const unsigned addresses = 1 + ((words_[0] >> 8) & 3);
        const unsigned vectors = (words_[0] >> 10) & 63;
        if (vectors <= addresses || ((fiw_ & 0x20000) && vectors > wordsPerBlock)) return;
        const unsigned addressWords = vectors - addresses;
        const unsigned vectorEnd = vectors + addressWords;
        if (vectorEnd > words_.size() || ((words_[0] >> 4) & 15) > addressWords) return;
        for (unsigned i = 1; i < addresses; ++i) if (!checksum4(words_[i])) return;

        std::array<Page, wordsPerPhase / 2> pages;
        unsigned numPages = 0;
        std::bitset<wordsPerPhase> used;
        std::array<unsigned, wordsPerPhase> spanLengths{};
        for (unsigned a = addresses, v = vectors; a < vectors;) {
            const uint32_t address = words_[a];
            const bool isShort = address > 0x8000 && address <= 0x1e0000;
            uint64_t capcode = 0;
            if (isShort) capcode = address - 0x8000;
            else if (a + 1 < vectors) capcode = longCapcode(address, words_[a + 1]);
            if (!capcode) return;
            const uint32_t vector = words_[v];
            if (!checksum4(vector) || ((vector >> 4) & 7) != 5) return;
            const unsigned start = (vector >> 7) & 127;
            const unsigned count = vector >> 14;
            if (start < vectorEnd || count < 2) return;
            // A long address puts the fragment header in its second vector word.
            const unsigned header = isShort ? start : v + 1;
            const unsigned body = start + isShort;
            const unsigned spanSize = count - !isShort;
            if (start + spanSize > words_.size()) return;
            // Identical spans may be addressed to several pagers, but no
            // message can borrow some of another message's words.
            if (spanLengths[start]) {
                if (spanLengths[start] != spanSize) return;
            } else {
                for (unsigned i = start; i < start + spanSize; ++i) {
                    if (used[i]) return;
                    used.set(i);
                }
                spanLengths[start] = spanSize;
            }
            const unsigned length = alphaLength(words_[header], std::span(words_).subspan(body, count - 1));
            if (!length) return;
            pages[numPages++] = {capcode, body, length};
            a += isShort ? 1 : 2;
            v += isShort ? 1 : 2;
        }
        for (unsigned i = vectorEnd; i < words_.size(); ++i) {
            // Unused positions retain the phase's alternating idle word pattern.
            if (!used[i] && words_[i] != (i % 2 ? 0U : infoMask)) return;
        }
        for (unsigned i = 0; i < numPages; ++i) {
            const auto& page = pages[i];
            auto text = "1600/2 ALN capcode " + std::to_string(page.capcode) +
                        " cycle " + std::to_string((fiw_ >> 4) & 15) +
                        " frame " + std::to_string((fiw_ >> 8) & 127) + ": ";
            text.reserve(text.size() + page.length);
            const auto body = std::span(words_).subspan(page.body);
            for (unsigned j = 1; j <= page.length; ++j) text += char(character(body, j));
            sink_.report({frameTick_ / 4, "FLEX", std::move(text), {}});
        }
    }

    Sink sink_;
    State state_ = State::Hunt;
    std::optional<int64_t> nextTick_;
    std::array<int16_t, samplesPerSymbol> window_{};
    std::array<Lane, samplesPerSymbol> lanes_{};
    std::optional<Candidate> candidate_;
    std::array<uint32_t, wordsPerPhase> words_;
    int64_t lockAt_ = 0, nextSymbol_ = 0, frameTick_ = 0;
    int sum_ = 0, low_ = 0, high_ = 0, center_ = 0, margin_ = 0, huntSamples_ = 0;
    unsigned cursor_ = 0, count_ = 0;
    bool inverted_ = false;
    uint64_t serial_ = 0;
    uint32_t fiw_ = 0;
};
} // namespace

std::unique_ptr<Decoder> flex(Config, Sink sink) {
    return std::make_unique<Flex>(std::move(sink));
}
} // namespace zdx::hf
