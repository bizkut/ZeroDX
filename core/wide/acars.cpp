#include "core/wide/wide.hpp"
#include "core/wide/acars_fields.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace zdx::hf {
namespace {
// ARINC 618-6 §§2.1–2.3, 3.4 and 4.2–4.4 (VHF ACARS).
constexpr uint8_t stx = 0x02, etx = 0x03, nak = 0x15, del = 0x7f;
constexpr unsigned samples_per_bit = 5;
// Last 8 pre-key ones, +, *, SYN, SYN, SOH, including their parity bits.
// The oldest received bit is at the least significant end of the register.
constexpr uint64_t sync = 0x0116162aabff, sync_mask = 0xffffffffffff;
constexpr size_t header_length = 12, text_limit = 220;
constexpr unsigned weak_limit = 8;

constexpr bool digit(char c) { return c >= '0' && c <= '9'; }
constexpr bool upper(char c) { return c >= 'A' && c <= 'Z'; }
constexpr bool letter(char c) { return upper(c) || (c >= 'a' && c <= 'z'); }
constexpr bool alnum(char c) { return digit(c) || upper(c); }
constexpr bool printable(char c) { return c >= ' ' && c <= '~'; }
constexpr bool layout(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

constexpr uint16_t bcs_byte(uint16_t bcs, uint8_t octet) {
    bcs ^= octet;
    for (int i = 0; i < 8; ++i)
        bcs = uint16_t((bcs >> 1) ^ ((bcs & 1) ? 0x8408 : 0));
    return bcs;
}
static_assert(bcs_byte(bcs_byte(0, 0xcb), 0x37) == 0x6b3e); // ARINC 618 §2.2.10 example

class Acars final : public Decoder {
    struct Lane {
        uint64_t bits = 0;
        float score = 0;
    };
    enum class Stage { Hunt, Block };
    Sink sink_;
    const bool timed_;
    std::array<float, 8> samples_{};
    std::array<Lane, samples_per_bit> lanes_{};
    unsigned cursor_ = 0, lane_ = 0;
    float dc_ = 0;
    std::optional<int64_t> expected_;
    int64_t sync_until_ = 0, sync_at_ = 0, due_ = 0, frame_at_ = 0;
    float sync_score_ = 0, phase_ = 0, level_ = 0;
    bool picking_sync_ = false, sync_inverted_ = false, inverted_ = false;
    Stage stage_ = Stage::Hunt;
    // From the mode character through the suffix, two BCS octets and DEL.
    std::array<uint8_t, header_length + 1 + text_limit + 1 + 3> block_;
    size_t size_ = 0, end_ = 0; // end_: past the suffix, once received
    unsigned damaged_ = 0;      // characters with bad parity
    unsigned weak_ = 0;
    std::array<char, header_length> header_;
    std::array<char, text_limit> text_;
    size_t text_size_ = 0;
    uint8_t byte_ = 0;
    unsigned bits_ = 0;
    bool down_ = false;

    float sample(unsigned back) const { return samples_[(cursor_ - back) & 7]; }
    // Matched to the common polarity of the two MSK tones near an edge:
    // either tone has the sign of the bit after the boundary, its inverse
    // before the boundary. The bit clock is five samples, not a UART clock.
    float slope(unsigned back) const {
        return sample(back - 1) + sample(back - 2) - sample(back + 1) - sample(back + 2);
    }

    bool header_ok() {
        const char mode = header_[0], ack = header_[8], block = header_[11];
        down_ = digit(block);
        if (down_) {
            if ((mode != '2' && (mode < '@' || mode > ']')) ||
                (ack != nak && !letter(ack))) return false;
        } else if ((!letter(block) && block != 0) || (mode != '2' && (mode < '`' || mode > '}')) ||
                   (ack != nak && !digit(ack))) return false;

        auto address = std::string_view(header_.data() + 1, 7);
        const auto start = address.find_first_not_of('.');
        const bool all_call = !down_ && std::all_of(address.begin(), address.end(), [](char c) { return c == 0; });
        if (!all_call && (start == address.npos ||
            !std::all_of(address.begin() + start, address.end(), [](char c) { return alnum(c) || c == '-'; }) ||
            std::none_of(address.begin() + start, address.end(), alnum))) return false;

        const char a = header_[9], b = header_[10];
        // ARINC 620 §§4.9, 5.9: AMS protected data uses P0..P9, PA..PC.
        if (a == 'P' && (digit(b) || (b >= 'A' && b <= 'C'))) return false;
        return (printable(a) && printable(b)) || (a == '_' && b == del);
    }

    void publish(unsigned repaired) {
        if (!sink_.report) return;
        const std::string_view text(text_.data(), text_size_);
        // §3.4: downlink MSN sequence 'A' is the first block; ETX alone
        // is also used on the last fragment. Uplink text has no first-block
        // indicator, so do not publish it as a complete message.
        if (!text.empty() && (!down_ || text.size() < 10 ||
            !alnum(text[0]) || !digit(text[1]) || !digit(text[2]) || text[3] != 'A' ||
            !std::all_of(text.begin() + 4, text.begin() + 10, alnum))) return;

        std::string line = repaired ? "Repaired: Label " : "Label ";
        line.reserve(49 + text.size());
        line += header_[9];
        if (header_[10] == del) line += "DEL";
        else line += header_[10];
        line += " aircraft=";
        auto address = std::string_view(header_.data() + 1, 7);
        if (address.front() == 0) line += "ALL CALL";
        else line += address.substr(address.find_first_not_of('.'));
        if (!text.empty()) {
            line += " flight=";
            line += text.substr(4, 6);
            const auto body = text.substr(10);
            if (const auto first = body.find_first_not_of(" \t\r\n"); first != body.npos) {
                line += ": ";
                bool pending = false;
                for (char c : body.substr(first)) {
                    if (layout(c)) { pending = true; continue; }
                    if (pending) line += ' ';
                    line += c;
                    pending = false;
                }
            }
        }
        AcarsMessage m;
        m.label = {header_.data() + 9, 2};
        if (address.front() == 0) m.aircraft = "All aircraft";
        else m.aircraft = address.substr(address.find_first_not_of('.'));
        if (!text.empty()) {
            m.number = text.substr(0, 4);
            m.flight = text.substr(4, 6);
            m.text = text.substr(10);
        }
        m.mode = header_[0];
        m.ack = header_[8];
        m.block = header_[11];
        m.down = down_;
        if (timed_) m.tick = frame_at_;
        m.repaired = int(repaired);
        sink_.report({frame_at_, "ACARS", std::move(line), std::nullopt, acars_fields(m)});
    }

    // What flipping one bit of a character, with `after` characters behind it,
    // changes in the BCS.
    static uint16_t flip(unsigned bit, size_t after) {
        uint16_t change = bcs_byte(0, uint8_t(1u << bit));
        while (after--) change = bcs_byte(change, 0);
        return change;
    }

    // Corrects at most two wrong bits. Parity must point at each damaged
    // character, so a repair tries at most 136 of the 65536 BCS values; two
    // wrong bits in one character pass parity and stay rejected. A second
    // possible repair rejects the block. Returns the bits changed, 0 for none.
    unsigned repair(uint16_t error) {
        std::array<size_t, 2> at{};
        size_t bad = 0;
        for (size_t i = 0; i < end_; ++i)
            if ((std::popcount(block_[i]) & 1) == 0) at[bad++] = i; // damaged_ limits these to 2
        // Only the BCS itself is wrong: the characters stand as received.
        if (!bad) return std::has_single_bit(error) ? 1 : 0;
        unsigned found = 0, changed = 0;
        std::array<uint8_t, 2> fix{};
        for (unsigned a = 0; a < 8; ++a) {
            const uint16_t left = error ^ flip(a, end_ - 1 - at[0]);
            if (bad == 1) {
                if (left && !std::has_single_bit(left)) continue;
                ++found;
                changed = left ? 2 : 1;
                fix[0] = uint8_t(1u << a);
            } else for (unsigned b = 0; b < 8; ++b) {
                if (left != flip(b, end_ - 1 - at[1])) continue;
                ++found;
                changed = 2;
                fix = {uint8_t(1u << a), uint8_t(1u << b)};
            }
        }
        if (found != 1) return 0;
        for (size_t i = 0; i < bad; ++i) block_[at[i]] ^= fix[i];
        return changed;
    }

    void complete() {
        stage_ = Stage::Hunt;
        if (block_[end_ + 2] != del) return; // odd parity as it stands
        // The BCS is raw, uncomplemented CRC-16/CCITT in wire byte order.
        // Odd parity also participates in the CRC (mode through ETX).
        uint16_t bcs = 0;
        for (size_t i = 0; i < end_; ++i) bcs = bcs_byte(bcs, block_[i]);
        const uint16_t error = bcs ^ uint16_t(block_[end_] | block_[end_ + 1] << 8);
        unsigned repaired = 0;
        if (error || damaged_) {
            repaired = repair(error);
            if (!repaired) return;
        }
        for (size_t i = 0; i < header_length; ++i) header_[i] = char(block_[i] & 0x7f);
        if (!header_ok()) return;
        text_size_ = 0;
        if (end_ > header_length + 1) {
            if ((block_[header_length] & 0x7f) != stx) return;
            for (size_t i = header_length + 1; i + 1 < end_; ++i) {
                const char c = char(block_[i] & 0x7f);
                if (!printable(c) && !layout(c)) return;
                text_[text_size_++] = c;
            }
        }
        publish(repaired);
    }

    void octet(uint8_t v) {
        block_[size_++] = v;
        if (end_) {
            if (size_ == end_ + 3) complete();
            return;
        }
        const bool good = std::popcount(v) & 1;
        if (!good && ++damaged_ > 2) { stage_ = Stage::Hunt; return; }
        const char c = char(v & 0x7f);
        // An undamaged header is checked at once, to resume the hunt early.
        if (size_ == header_length && !damaged_) {
            for (size_t i = 0; i < header_length; ++i) header_[i] = char(block_[i] & 0x7f);
            if (!header_ok()) { stage_ = Stage::Hunt; return; }
        }
        if (size_ <= header_length || !good) {
            if (size_ == header_length + 1 + text_limit + 1) stage_ = Stage::Hunt;
            return;
        }
        // A suffix directly after the header, or after at least one character.
        if (c == etx && size_ != header_length + 2) { end_ = size_; return; }
        // ETB, other controls and overlength text.
        const bool valid = size_ == header_length + 1 ? c == stx : printable(c) || layout(c);
        if (!valid || size_ == header_length + 1 + text_limit + 1) stage_ = Stage::Hunt;
    }

    void symbol(float soft) {
        // A weak bit is often still right, and the BCS decides. Several mean the
        // signal ended.
        if (std::abs(soft) < .12f * level_ && ++weak_ > weak_limit) { stage_ = Stage::Hunt; return; }
        byte_ |= uint8_t(((soft > 0) != inverted_) << bits_);
        if (++bits_ == 8) {
            const uint8_t v = byte_;
            bits_ = byte_ = 0;
            octet(v);
        }
    }

    void push_sample(int64_t at, float value) {
        dc_ += (value - dc_) * .01f;
        cursor_ = (cursor_ + 1) & 7;
        samples_[cursor_] = value - dc_;
        // Assign each possible symbol phase its own preamble detector. Use
        // the energy of the centered edge correlator to choose among hits.
        auto& lane = lanes_[lane_];
        lane_ = (lane_ + 1) % samples_per_bit;
        // A three-sample delay gives the edge correlator and timing loop
        // samples from both adjacent bit cells.
        const float soft = slope(3);
        const float center = std::abs(soft);
        lane.bits = (lane.bits >> 1) | (uint64_t(soft > 0) << 47);
        lane.score += .125f * (center - lane.score);
        // Nearby matches can be phase/polarity aliases of the same preamble.
        if ((lane.bits == sync || lane.bits == (sync ^ sync_mask)) &&
            (picking_sync_ || stage_ == Stage::Hunt || at - sync_at_ >= 2 * samples_per_bit)) {
            if (!picking_sync_) {
                picking_sync_ = true;
                sync_until_ = at + samples_per_bit - 1;
                sync_score_ = 0;
            }
            if (lane.score > sync_score_) {
                sync_score_ = lane.score;
                sync_at_ = at;
                sync_inverted_ = lane.bits != sync;
            }
        }
        if (picking_sync_ && at == sync_until_) {
            picking_sync_ = false;
            stage_ = Stage::Block;
            frame_at_ = sync_at_ - 3; // boundary between SOH and Mode
            due_ = sync_at_ + samples_per_bit;
            inverted_ = sync_inverted_;
            level_ = sync_score_;
            phase_ = 0;
            size_ = end_ = bits_ = damaged_ = weak_ = byte_ = 0;
        }
        if (stage_ == Stage::Hunt || at != due_) return;

        // Track clock drift by interpolating the peak of the edge correlator.
        const float early = std::abs(slope(4)), late = std::abs(slope(2));
        const float curvature = std::max(2 * center - early - late, .25f * center);
        if (curvature > 0) {
            const float peak = std::clamp(.5f * (late - early) / curvature, -1.f, 1.f);
            phase_ += .1f * (peak - phase_);
        }
        const int shift = (phase_ > .5f) - (phase_ < -.5f);
        phase_ -= float(shift);
        due_ = at + samples_per_bit + shift;
        symbol(soft);
        level_ += .125f * (center - level_);
    }

public:
    Acars(Sink sink, bool timed) : sink_(std::move(sink)), timed_(timed) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (pcm.empty()) return;
        if (expected_ && *expected_ != tick) finish();
        for (int16_t s : pcm) push_sample(tick++, float(s));
        expected_ = tick;
    }

    void finish() override {
        // The recording can end at the last DEL edge, before the centered
        // filter's lookahead. Use the received samples only, and only if the
        // clock reached that edge and no other bits remain to be decoded.
        if (stage_ == Stage::Block && end_ && size_ == end_ + 2 && bits_ == 7 && expected_ &&
            *expected_ >= due_ - 3 && *expected_ <= due_) {
            const int back = int(*expected_ - (due_ - 3) - 1);
            float soft = -sample(unsigned(back + 1)) - sample(unsigned(back + 2));
            if (back >= 1) soft += sample(unsigned(back - 1));
            if (back >= 2) soft += sample(unsigned(back - 2));
            symbol(soft);
        }
        stage_ = Stage::Hunt;
        picking_sync_ = false;
        expected_.reset();
        lanes_ = {};
        samples_ = {};
        dc_ = 0;
        cursor_ = lane_ = 0;
    }
};
} // namespace

std::unique_ptr<Decoder> acars(Config config, Sink sink) {
    return std::make_unique<Acars>(std::move(sink), config.timed);
}
} // namespace zdx::hf
