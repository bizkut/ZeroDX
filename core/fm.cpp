#include "core/fm.hpp"
#include "core/types.hpp"

namespace zdx::fm {
namespace {
// MSB first, the polynomial remainder of an entire 26-bit word equals its
// offset word.
constexpr uint32_t block_mask = (1u << 26) - 1;
uint32_t syndrome(uint32_t block) {
    for (int shift = 15; shift >= 0; --shift)
        if (block & (1u << (shift + 10))) block ^= 0x5b9u << shift;
    return block;
}

constexpr char hex[] = "0123456789ABCDEF";

// The RDS basic character set (EN 50067 Annex E) matches ASCII from 0x20 to
// 0x7D except 0x24 (currency sign), 0x5E (horizontal bar) and 0x60 (double
// vertical bar). Those and all other bytes stay escapes, rather than
// pretending the rest of the RDS repertoire is ASCII or UTF-8.
void append_ps_byte(std::string& text, unsigned c) {
    if (c >= 0x20 && c <= 0x7D && c != 0x24 && c != 0x5E && c != 0x60) {
        text += static_cast<char>(c);
    } else {
        text += "\\x";
        text += hex[c >> 4];
        text += hex[c & 15];
    }
}
} // namespace

bool Rds::Timing::push(Complex symbol) {
    const bool bit = previous.real() * symbol.real() + previous.imag() * symbol.imag() < 0;
    previous = symbol;
    // The first symbol has no differential reference. Wait for 104 decodable
    // bits, then try all four consecutive offset words.
    for (size_t i = blocks.size() - 1; i > 0; --i)
        blocks[i] = ((blocks[i] << 1) & block_mask) | (blocks[i - 1] >> 25);
    blocks[0] = ((blocks[0] << 1) & block_mask) | bit;
    if (bits < 105) ++bits;
    const bool version_b = blocks[2] & (1u << 21);
    return bits == 105 && syndrome(blocks[0]) == 0x1b4 &&
           syndrome(blocks[3]) == 0x0fc && syndrome(blocks[2]) == 0x198 &&
           syndrome(blocks[1]) == (version_b ? 0x350u : 0x168u) &&
           (!version_b || (blocks[1] >> 10) == (blocks[3] >> 10));
}

Rds::Rds(int rate, Sink sink)
    : rate_(rate), sink_(std::move(sink)), baseband_(rate, 2300), step_(std::polar(1.0, -tau * 57000 / rate)) {}

void Rds::group(int64_t tick, const Timing& timing) {
    // Adjacent clock hypotheses can recover the same group. Two distinct
    // groups end at least 104 bit periods apart.
    if (last_group_ && tick - *last_group_ < 3 * phases * sample_rate / baseband_rate) return;
    last_group_ = tick;
    RdsGroup g{tick, static_cast<uint16_t>(timing.blocks[3] >> 10), 0, 'A', {}};
    const auto b = static_cast<uint16_t>(timing.blocks[2] >> 10);
    g.type = b >> 12;
    g.version = (b & 0x0800) ? 'B' : 'A';
    if (g.pi != ps_pi_ || (ps_mask_ && tick - ps_first_ > 5 * sample_rate)) {
        ps_pi_ = g.pi;
        ps_mask_ = 0;
    }
    if (g.type == 0) {
        const unsigned segment = b & 3;
        const unsigned mask = 1u << segment;
        const auto pair = static_cast<uint16_t>(timing.blocks[0] >> 10);
        if ((ps_mask_ & mask) && ps_[segment] != pair) ps_mask_ = 0;
        if (!ps_mask_) ps_first_ = tick;
        ps_[segment] = pair;
        ps_mask_ |= mask;
        if (ps_mask_ == 15) {
            for (auto value : ps_) {
                append_ps_byte(g.ps, value >> 8);
                append_ps_byte(g.ps, value & 255);
            }
            ps_mask_ = 0;
        }
    }
    sink_(g);
}

void Rds::push(double multiplex, int64_t sample, int64_t start) {
    const Complex baseband = baseband_.push(lo_ * multiplex);
    lo_ *= step_;
    if (++lo_samples_ == 4096) {
        lo_ /= std::abs(lo_);
        lo_samples_ = 0;
    }
    decimation_phase_ += baseband_rate;
    if (decimation_phase_ >= rate_) {
        decimation_phase_ -= rate_;
        const Complex x = baseband + (previous_ - baseband) * (double(decimation_phase_) / baseband_rate);
        // Correlate against the opposite-sign halves of a biphase symbol. Run
        // all sub-symbol phases in parallel: CRC chooses the phase, no stereo
        // pilot or decision-directed loop is required.
        const size_t middle = (cursor_ + phases / 2) % phases;
        matched_ += x + window_[cursor_] - 2.0 * window_[middle];
        window_[cursor_] = x;
        auto& timing = timing_[cursor_];
        if (timing.push(matched_)) group(start + sample * sample_rate / rate_, timing);
        cursor_ = (cursor_ + 1) % phases;
    }
    previous_ = baseband;
}

std::string Rds::text(const RdsGroup& g) {
    std::string text = "PI=";
    for (int shift = 12; shift >= 0; shift -= 4) text += hex[(g.pi >> shift) & 15];
    text += " group=";
    text += std::to_string(g.type);
    text += g.version;
    if (!g.ps.empty()) text += " PS=" + g.ps;
    return text;
}
} // namespace zdx::fm
