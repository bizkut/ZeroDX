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
    enum class Stage { Hunt, Header, AfterHeader, Text, BcsLow, BcsHigh, End };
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
    std::array<char, header_length> header_;
    std::array<char, text_limit> text_;
    size_t header_size_ = 0, text_size_ = 0;
    uint8_t byte_ = 0;
    unsigned bits_ = 0;
    uint16_t bcs_ = 0;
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

    void publish() {
        if (!sink_.report) return;
        const std::string_view text(text_.data(), text_size_);
        // §3.4: downlink MSN sequence 'A' is the first block; ETX alone
        // is also used on the last fragment. Uplink text has no first-block
        // indicator, so do not publish it as a complete message.
        if (!text.empty() && (!down_ || text.size() < 10 ||
            !alnum(text[0]) || !digit(text[1]) || !digit(text[2]) || text[3] != 'A' ||
            !std::all_of(text.begin() + 4, text.begin() + 10, alnum))) return;

        std::string line = "Label ";
        line.reserve(39 + text.size());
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
        sink_.report({frame_at_, "ACARS", std::move(line), std::nullopt, acars_fields(m)});
    }

    void octet(uint8_t v) {
        // The BCS is raw, uncomplemented CRC-16/CCITT in wire byte order.
        // Odd parity also participates in the CRC (mode through ETX).
        if (stage_ == Stage::BcsLow) {
            stage_ = v == uint8_t(bcs_) ? Stage::BcsHigh : Stage::Hunt;
            return;
        }
        if (stage_ == Stage::BcsHigh) {
            stage_ = v == uint8_t(bcs_ >> 8) ? Stage::End : Stage::Hunt;
            return;
        }
        const char c = char(v & 0x7f);
        if ((std::popcount(v) & 1) == 0) { stage_ = Stage::Hunt; return; }
        if (stage_ == Stage::End) {
            stage_ = Stage::Hunt;
            if (c == del) publish();
            return;
        }
        bcs_ = bcs_byte(bcs_, v);
        if (stage_ == Stage::Header) {
            header_[header_size_++] = c;
            if (header_size_ == header_length) stage_ = header_ok() ? Stage::AfterHeader : Stage::Hunt;
        } else if (stage_ == Stage::AfterHeader) {
            stage_ = c == stx ? Stage::Text : c == etx ? Stage::BcsLow : Stage::Hunt;
        } else if (c == etx && text_size_ != 0) {
            stage_ = Stage::BcsLow;
        } else if ((printable(c) || layout(c)) && text_size_ < text_limit) {
            text_[text_size_++] = c;
        } else {
            stage_ = Stage::Hunt; // Includes ETB, other controls, and overlength text.
        }
    }

    void symbol(float soft) {
        if (std::abs(soft) < .12f * level_) { stage_ = Stage::Hunt; return; }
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
            stage_ = Stage::Header;
            frame_at_ = sync_at_ - 3; // boundary between SOH and Mode
            due_ = sync_at_ + samples_per_bit;
            inverted_ = sync_inverted_;
            level_ = sync_score_;
            phase_ = 0;
            header_size_ = text_size_ = bits_ = bcs_ = byte_ = 0;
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
        if (stage_ == Stage::End && bits_ == 7 && expected_ &&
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
