#include "core/hf/hf.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace zdx::hf {
namespace {
// ITU-R M.493-16, Annex 1: §§ 1 and 3 (air interface), Fig. A1-1
// (diversity interleave), Tables A1-4.1, 4.7, 4.8 and 4.9.1 (call formats).
constexpr int bit_samples = sample_rate / 100;
constexpr double half_bit = bit_samples * 0.5;
constexpr int hop = 6, window = 96;
constexpr double confidence = 0.16;
constexpr int erased = -1;
constexpr int no_info = 126;
constexpr int request = 117, acknowledge = 122, end = 127;
constexpr int distress = 112, group = 114, individual = 120;
constexpr int short_body = 19, max_body = 21, distress_body = 14;
constexpr int closing_words = 8;
constexpr int phasing_words = 16; // includes the two DX format specifiers
constexpr int phasing_bits = 10 * phasing_words;
constexpr int64_t repeat_window = 15 * sample_rate;

using Symbol = int8_t;
using Symbols = std::span<const Symbol>;

bool agree(int& chosen, int symbol) {
    if (symbol == erased) return true;
    if (chosen != erased) return chosen == symbol;
    chosen = symbol;
    return true;
}

bool either(int first, int second, Symbol& result) {
    if (!agree(first, second) || first == erased) return false;
    result = static_cast<Symbol>(first);
    return true;
}

bool all(Symbols symbols, int value) {
    return std::ranges::all_of(symbols, [value](int symbol) { return symbol == value; });
}

bool decimal_pairs(Symbols symbols) {
    return std::ranges::all_of(symbols, [](int symbol) { return symbol >= 0 && symbol < 100; });
}

std::string mmsi(Symbols pairs) {
    // Five decimal pairs, final digit zero in the supported (non-M.1080) formats.
    if (!decimal_pairs(pairs) || pairs.back() % 10 != 0 || all(pairs, 0)) return {};
    std::string id;
    id.reserve(9);
    for (int symbol : pairs.first(4)) {
        id += static_cast<char>('0' + symbol / 10);
        id += static_cast<char>('0' + symbol % 10);
    }
    id += static_cast<char>('0' + pairs.back() / 10);
    return id;
}

bool position(Symbols pairs, const std::string& id, std::optional<Fix>& fix) {
    if (all(pairs, 99)) return true; // explicitly unavailable
    if (!decimal_pairs(pairs)) return false;
    // Q DD MM DDD MM, coded as five decimal pairs (Annex 1 § 8.1.2).
    int quadrant = pairs[0] / 10;
    int lat_degrees = 10 * (pairs[0] % 10) + pairs[1] / 10;
    int lat_minutes = 10 * (pairs[1] % 10) + pairs[2] / 10;
    int lon_degrees = 100 * (pairs[2] % 10) + pairs[3];
    int lon_minutes = pairs[4];
    if (quadrant > 3 || lat_minutes >= 60 || lon_minutes >= 60 ||
        60 * lat_degrees + lat_minutes > 90 * 60 ||
        60 * lon_degrees + lon_minutes > 180 * 60) return false;
    double lat = lat_degrees + lat_minutes / 60.0;
    double lon = lon_degrees + lon_minutes / 60.0;
    fix = Fix{quadrant >= 2 ? -lat : lat, quadrant % 2 != 0 ? -lon : lon, id};
    return true;
}

bool utc(Symbols pairs) {
    return all(pairs, 88) || (pairs[0] >= 0 && pairs[0] < 24 && pairs[1] >= 0 && pairs[1] < 60);
}

bool frequency(Symbols pairs) {
    if (all(pairs, no_info)) return true;
    if (!decimal_pairs(pairs)) return false;
    // Annex 1 Table A1-5: 0-2 = 100 Hz units, 3 = legacy MF/HF channel,
    // 40-42 = 10 Hz units. VHF and automatic-network fields are not supported.
    return pairs.size() == 3 ? pairs[0] < 40 : pairs[0] >= 40 && pairs[0] <= 42;
}

bool working_frequencies(Symbols pairs, bool data) {
    if (pairs.size() != 6 && !(data && pairs.size() == 8)) return false;
    const auto width = pairs.size() / 2;
    return frequency(pairs.first(width)) && frequency(pairs.last(width));
}

bool parse(int format, Symbols body, int eos, Report& report) {
    if (format == distress) {
        static constexpr std::array names{
            "fire/explosion", "flooding", "collision", "grounding", "listing/capsizing",
            "sinking", "disabled and adrift", "undesignated distress", "abandoning ship",
            "piracy/armed robbery", "man overboard"
        };
        if (body.size() != distress_body || eos != end || body[5] < 100 || body[5] > 110 ||
            !utc(body.subspan(11, 2)) || (body[13] != 109 && body[13] != 113)) return false;
        // 113 is the MF/HF FEC option of M.493-15, Table A1-4.1.
        auto from = mmsi(body.first(5));
        if (from.empty() || !position(body.subspan(6, 5), from, report.position)) return false;
        report.text = "Distress MMSI " + from + ": " + names[static_cast<size_t>(body[5] - 100)];
        return true;
    }

    if (body.size() < short_body) return false;
    const int category = body[5], command = body[11], reason = body[12];
    const auto field = body.subspan(13);
    const auto to = mmsi(body.first(5));
    const auto from = mmsi(body.subspan(6, 5));
    if (to.empty() || from.empty()) return false;

    if (format == individual && category == 108 && command == 121 && reason == no_info) {
        // Position request/acknowledgement has a different field layout from Pos2.
        if (eos == request) {
            if (field.size() != 6 || !all(field, no_info)) return false;
        } else if (eos == acknowledge) {
            if (field.size() != 8 || field[5] != no_info || !utc(field.last(2)) ||
                (!all(field.first(5), no_info) && !position(field.first(5), from, report.position))) return false;
        } else return false;
        report.text = eos == request ? "Urgency position request MMSI " : "Urgency position acknowledgement MMSI ";
    } else {
        if (category != 100) return false;
        const bool data = command == 106 || command == 113 || command == 115;
        if (format == group) {
            if (eos != end || (command != 109 && command != 113) || reason != no_info ||
                field.size() != 6 || !working_frequencies(field, data)) return false;
        } else {
            if (eos != request && eos != acknowledge) return false;
            if (command == 104) {
                if (eos != acknowledge || reason < 100 || reason > 109 ||
                    !working_frequencies(field, false)) return false;
            } else if (command == 103) {
                if (reason != no_info || field.size() != 6 || !all(field, no_info)) return false;
            } else {
                if ((command != 109 && !data) || reason != no_info) return false;
                if (eos == request && field.size() == 6 && field[0] == 55) {
                    if (!position(field.last(5), from, report.position)) return false;
                } else if (!working_frequencies(field, data)) return false;
            }
        }
        report.text = format == group ? "Routine group MMSI " : "Routine individual MMSI ";
    }
    report.text += from + " to " + to;
    if (category == 100 && format == individual)
        report.text += eos == request ? " (request)" : " (acknowledgement)";
    return true;
}

class Discriminator {
    using Complex = std::complex<double>;
    struct Block {
        Complex high{}, low{};
        double energy = 0;
    };

public:
    explicit Discriminator(int tone) {
        if (tone <= 85 || tone >= sample_rate / 2 - 85)
            throw std::invalid_argument("DSC center ±85 Hz must lie between DC and Nyquist");
        high_step_ = std::polar(1.0, (tone + 85) * (2 * std::numbers::pi / sample_rate));
        low_step_ = std::polar(1.0, (tone - 85) * (2 * std::numbers::pi / sample_rate));
    }

    double push(int16_t pcm, int64_t samples) {
        const double value = pcm;
        block_.high += value * high_;
        block_.low += value * low_;
        block_.energy += value * value;
        high_ *= high_step_;
        low_ *= low_step_;
        if (samples % hop != 0) return 0;
        auto& old = blocks_[next_];
        total_.high += block_.high - old.high;
        total_.low += block_.low - old.low;
        total_.energy += block_.energy - old.energy;
        old = std::exchange(block_, {});
        next_ = (next_ + 1) % blocks_.size();
        if (samples < window || total_.energy <= 0) return 0;
        // M.493 § 1.4: high is B (bit 0), low is Y (bit 1).
        return 2 * (std::norm(total_.low) - std::norm(total_.high)) / (window * total_.energy);
    }

private:
    std::array<Block, window / hop> blocks_{};
    Block block_, total_;
    Complex high_{1}, low_{1}, high_step_, low_step_;
    size_t next_ = 0;
};

class Dsc final : public Decoder {
    struct History {
        Symbol word = erased;
        uint8_t dots = 0;
    };
    struct Seen {
        std::array<Symbol, max_body + 2> sequence{};
        size_t size = 0;
        int64_t tick = 0;
    };

public:
    Dsc(Config config, Sink sink)
        : discriminator_(config.tone == 0 ? 1700 : config.tone), sink_(std::move(sink)),
          reverse_(config.reverse) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (samples_ == 0) origin_ = tick;
        for (const auto value : pcm) {
            const double score = discriminator_.push(value, ++samples_);
            if (samples_ >= window && samples_ % hop == 0)
                slice(samples_ - window / 2, reverse_ ? -score : score);
        }
    }

    void finish() override {
        if (active_) reject("Incomplete DSC call");
    }

private:
    void slice(int64_t center, double score) {
        const int level = score > confidence ? 1 : score < -confidence ? 0 : erased;
        if (level != erased) {
            if (level != level_ && level_ != erased) {
                const double transition = static_cast<double>(center - hop);
                if (!next_bit_) next_bit_ = transition + half_bit;
                else {
                    const double error = std::remainder(transition + half_bit - *next_bit_, bit_samples);
                    if (std::abs(error) < half_bit * 0.5) *next_bit_ += error * 0.25;
                }
            }
            level_ = level;
            last_signal_ = center;
        } else if (center - last_signal_ >= bit_samples) level_ = erased;
        if (next_bit_ && center >= *next_bit_) {
            *next_bit_ += bit_samples;
            bit(center, level);
            if (!active_ && center - last_signal_ >= 4 * bit_samples) next_bit_.reset();
        }
    }

    const History& history(size_t age) const {
        return history_[(history_next_ + history_.size() - 1 - age) % history_.size()];
    }

    bool sync() {
        // A short (20 bit) dot train is legal on MF/HF. Allow errors in it;
        // character recognition, never the end of the dot train, sets alignment.
        if (history(phasing_bits).dots < 14) return false;
        const auto at = [this](int slot) { return history(10 * (phasing_words - 1 - slot)).word; };
        int dx = 0, rx = 0;
        for (int i = 0; i < 8; ++i) {
            dx += i < 6 && at(2 * i) == 125;
            rx += at(2 * i + 1) == 111 - i;
        }
        // M.493 § 3.3: at least one RX, with two more verified phasing
        // characters. They need not be contiguous.
        if (rx == 0 || dx + rx < 3) return false;
        int chosen = erased;
        count_format_ = (at(12) != erased) + (at(14) != erased);
        format_conflict_ = !agree(chosen, at(12)) || !agree(chosen, at(14));
        format_ = chosen;
        return true;
    }

    void bit(int64_t center, int value) {
        const unsigned data = value == 1 ? 1u : 0u;
        word_ = (word_ >> 1) | (data << 9);
        erasures_ = (erasures_ >> 1) | ((value == erased ? 1u : 0u) << 9);
        const unsigned zeros = 7 - std::popcount(word_ & 127u);
        const unsigned check = ((word_ >> 7) & 1u) * 4 + ((word_ >> 8) & 1u) * 2 + (word_ >> 9);
        const Symbol symbol = erasures_ == 0 && zeros == check ? static_cast<Symbol>(word_ & 127) : erased;
        const bool alternating = value != erased && previous_ != erased && value != previous_;
        dots_ = (dots_ << 1) | static_cast<unsigned>(alternating);
        previous_ = value;
        history_[history_next_] = {symbol, static_cast<uint8_t>(std::popcount(dots_ & 0x7ffffu))};
        history_next_ = (history_next_ + 1) % history_.size();
        if (sync()) {
            if (active_ && sink_.status) sink_.status("Incomplete DSC call before new phasing");
            active_ = true;
            at_ = bit_in_word_ = 0;
            start_ = origin_ + center - phasing_bits * bit_samples + bit_samples / 2;
        } else if (active_ && ++bit_in_word_ == 10) {
            bit_in_word_ = 0;
            wire_[at_++] = symbol;
            word_received(value != erased);
        }
    }

    void word_received(bool carrier) {
        if (at_ == 4) {
            // RX format copies are interleaved with the first two DX message characters.
            count_format_ += (wire_[1] != erased) + (wire_[3] != erased);
            if (format_conflict_ || !agree(format_, wire_[1]) || !agree(format_, wire_[3]) ||
                format_ == erased || (format_ == distress && count_format_ < 2)) {
                reject("Corrupt DSC format specifier");
                return;
            }
            if (format_ != distress && format_ != group && format_ != individual) {
                reject("Unsupported DSC call format");
                return;
            }
        }
        if (at_ < 4) return;
        const int body = (at_ - closing_words) / 2;
        const int max = format_ == distress ? distress_body : format_ == group ? short_body : max_body;
        if (at_ != 2 * body + closing_words || (body != short_body && body != max)) return;
        if (carrier && close(body)) {
            active_ = false;
        } else {
            // A primary EOS at the short length cannot also be a field of
            // the supported long layouts. Don't wait for nonexistent symbols.
            const int eos = wire_[2 * body];
            if (body == max || eos == request || eos == acknowledge || eos == end)
                reject(carrier ? "Malformed or unsupported DSC call" : "Incomplete DSC call");
        }
    }

    bool close(int size) {
        // The closing eight raw slots are EOS, RX, ECC, RX, EOS, EOS, EOS, ECC.
        const auto* const closing = wire_.data() + 2 * size;
        int eos = erased;
        for (int index : {0, 4, 5, 6})
            if (!agree(eos, closing[index])) return false;
        if (eos != request && eos != acknowledge && eos != end) return false;
        Symbol ecc;
        if (!either(closing[2], closing[7], ecc)) return false;

        std::array<Symbol, max_body + 2> sequence{};
        sequence[0] = static_cast<Symbol>(format_);
        int check = format_ ^ eos;
        for (int i = 0; i < size; ++i) {
            if (!either(wire_[2 * i], wire_[2 * i + 5], sequence[i + 1])) return false;
            check ^= sequence[i + 1];
        }
        if (check != ecc) return false;
        sequence[size + 1] = static_cast<Symbol>(eos);

        Report report{start_, "DSC", {}, {}};
        if (!parse(format_, Symbols(sequence).subspan(1, size), eos, report)) return false;
        if (sink_.report && !duplicate(Symbols(sequence).first(size + 2))) sink_.report(std::move(report));
        return true;
    }

    bool duplicate(Symbols sequence) {
        // Keep canonical logical symbols, not rendered text (different frequency
        // selections, for example, can have identical display strings).
        for (auto& entry : seen_) {
            if (entry.size == sequence.size() && start_ - entry.tick <= repeat_window &&
                std::ranges::equal(sequence, Symbols(entry.sequence).first(entry.size))) {
                entry.tick = start_;
                return true;
            }
        }
        auto unused = std::ranges::find(seen_, 0u, &Seen::size);
        auto& slot = *(unused != seen_.end() ? unused : std::ranges::min_element(seen_, {}, &Seen::tick));
        std::ranges::copy(sequence, slot.sequence.begin());
        slot.size = sequence.size();
        slot.tick = start_;
        return false;
    }

    void reject(std::string_view status) {
        active_ = false;
        if (sink_.status) sink_.status(status);
    }

    Discriminator discriminator_;
    Sink sink_;
    bool reverse_;
    std::optional<double> next_bit_;
    int64_t samples_ = 0, origin_ = 0, last_signal_ = 0, start_ = 0;
    int level_ = erased, previous_ = erased;
    unsigned word_ = 0, erasures_ = 1023, dots_ = 0;
    std::array<History, phasing_bits + 1> history_{};
    size_t history_next_ = 0;
    std::array<Symbol, 2 * max_body + closing_words> wire_{};
    int at_ = 0, bit_in_word_ = 0, format_ = erased, count_format_ = 0;
    bool active_ = false, format_conflict_ = false;
    std::array<Seen, 16> seen_{};
};
} // namespace

std::unique_ptr<Decoder> dsc(Config config, Sink sink) {
    return std::make_unique<Dsc>(config, std::move(sink));
}
} // namespace zdx::hf
