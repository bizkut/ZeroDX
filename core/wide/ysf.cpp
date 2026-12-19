#include "core/wide/wide.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <string>
#include <utility>

namespace zdx::hf {
namespace {
// Yaesu Amateur Radio Digital Standards rev 1.02, §§3.2, 4.2–4.5 and appendices A/B.
// https://connect.yaesu.com/indivisual/wp-content/uploads/2024/12/C4FM_digital.pdf
constexpr int samples_per_symbol = 10;
constexpr int sync_symbols = 20, fich_symbols = 100, body_symbols = 360;
constexpr int level[] = {1, 3, -1, -3};
constexpr auto sync_levels = [] {
    std::array<int, sync_symbols> out{};
    constexpr uint64_t sync = 0xd471c9634d;
    for (int i = 0; i < sync_symbols; ++i)
        out[i] = level[(sync >> (2 * (sync_symbols - 1 - i))) & 3];
    return out;
}();
constexpr auto sync_sum = [] {
    int sum = 0;
    for (int s : sync_levels) sum += s;
    return sum;
}();
constexpr auto sync_variance = [] {
    int squares = 0;
    for (int s : sync_levels) squares += s * s;
    return sync_symbols * squares - sync_sum * sync_sum;
}();

constexpr unsigned convolution(unsigned reg) {
    return ((std::popcount(reg & 0x19) & 1U) << 1) | (std::popcount(reg & 0x17) & 1U);
}
constexpr auto low_branch = [] {
    std::array<unsigned, 16> out{};
    for (unsigned s = 0; s < out.size(); ++s) out[s] = convolution(s);
    return out;
}();

// 20 rows, N/20 columns on air. Get() reads one interleaved soft symbol.
// Trace from state zero: the last four input bits terminate the encoder.
template<size_t N, typename Get>
std::array<uint8_t, N / 8> viterbi(Get get) {
    static_assert(N % 20 == 0 && N % 8 == 4);
    std::array<uint16_t, N> history;
    std::array<int, 16> paths[2];
    auto* metric = &paths[0];
    auto* next = &paths[1];
    metric->fill(1 << 28);
    (*metric)[0] = 0;
    for (size_t i = 0; i < N; ++i) {
        const int symbol = get((i % (N / 20)) * 20 + i / (N / 20));
        int cost[4];
        for (int k = 0; k < 4; ++k) {
            const int error = symbol - 16 * level[k];
            cost[k] = error * error;
        }
        unsigned choices = 0;
        for (unsigned s = 0; s < 16; ++s) {
            const unsigned from = s >> 1;
            const unsigned d = low_branch[s];
            const int a = (*metric)[from] + cost[d];
            const int b = (*metric)[from | 8] + cost[d ^ 3];
            (*next)[s] = a <= b ? a : b;
            choices |= static_cast<unsigned>(b < a) << s;
        }
        history[i] = static_cast<uint16_t>(choices);
        std::swap(metric, next);
    }
    std::array<uint8_t, N / 8> out{};
    unsigned state = 0;
    for (size_t i = N; i-- > 0;) {
        if (i < 8 * out.size()) out[i / 8] |= (state & 1) << (7 - i % 8);
        state = (state >> 1) | (((history[i] >> state) & 1U) << 3);
    }
    return out;
}

// Systematic extended Golay (24,12,8), generator from Yaesu appendix A.
// Table maps each syndrome to the data-bit mask of a unique error of weight 0–3.
constexpr std::array<unsigned, 12> parity_rows{
    0xc75, 0x63b, 0xf68, 0x7b4, 0x3da, 0xd99, 0x6cd, 0x367, 0xdc6, 0xa97, 0x93e, 0x8eb,
};
constexpr unsigned parity(unsigned data) {
    unsigned p = 0;
    for (unsigned i = 0; i < parity_rows.size(); ++i)
        if (data & (0x800U >> i)) p ^= parity_rows[i];
    return p;
}
constexpr auto golay_correction = [] {
    std::array<int16_t, 4096> out;
    out.fill(-1);
    out[0] = 0;
    unsigned s[24];
    for (int i = 0; i < 24; ++i)
        s[i] = i < 12 ? 1U << i : parity_rows[23 - i];
    for (int i = 0; i < 24; ++i) {
        out[s[i]] = (1U << i) >> 12;
        for (int j = 0; j < i; ++j) {
            out[s[i] ^ s[j]] = ((1U << i) | (1U << j)) >> 12;
            for (int k = 0; k < j; ++k)
                out[s[i] ^ s[j] ^ s[k]] = ((1U << i) | (1U << j) | (1U << k)) >> 12;
        }
    }
    return out;
}();

bool check_crc(std::span<const uint8_t> bytes) {
    uint16_t crc = 0;
    for (uint8_t b : bytes.first(bytes.size() - 2)) {
        crc ^= b << 8;
        for (int i = 0; i < 8; ++i)
            crc = static_cast<uint16_t>((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    const size_t n = bytes.size();
    return (crc ^ 0xffff) == ((bytes[n - 2] << 8) | bytes[n - 1]);
}

constexpr auto whitening = [] {
    std::array<uint8_t, 20> out{};
    unsigned pn = 0x1c9;
    for (auto& byte : out) {
        for (int bit = 7; bit >= 0; --bit) {
            byte |= (pn & 1) << bit;
            pn = (pn >> 1) | (((pn ^ (pn >> 4)) & 1) << 8);
        }
    }
    return out;
}();
static_assert(whitening[0] == 0x93 && whitening[1] == 0xd7);

struct Fich {
    std::array<uint8_t, 6> bytes;
    int fi() const { return bytes[0] >> 6; }
    int cs() const { return (bytes[0] >> 4) & 3; }
    int cm() const { return (bytes[0] >> 2) & 3; }
    int bn() const { return bytes[0] & 3; }
    int bt() const { return bytes[1] >> 6; }
    int fn() const { return (bytes[1] >> 3) & 7; }
    int ft() const { return bytes[1] & 7; }
    bool narrow() const { return bytes[2] & 0x40; }
    int mr() const { return (bytes[2] >> 3) & 7; }
    bool voip() const { return bytes[2] & 0x04; }
    int dt() const { return bytes[2] & 3; }
    bool squelch() const { return !(bytes[3] & 0x80); }
    int sc() const { return bytes[3] & 0x7f; }
};

std::optional<Fich> decode_fich(const std::array<int8_t, fich_symbols>& symbols) {
    const auto coded = viterbi<fich_symbols>([&](size_t i) { return symbols[i]; });
    uint64_t words = 0;
    for (int i = 0; i < 12; i += 3) {
        const unsigned data = (coded[i] << 4) | (coded[i + 1] >> 4);
        const unsigned check = ((coded[i + 1] & 15) << 8) | coded[i + 2];
        const int fix = golay_correction[parity(data) ^ check];
        if (fix < 0) return std::nullopt;
        words = (words << 12) | (data ^ fix);
    }
    Fich fich;
    for (int i = 0; i < 6; ++i) fich.bytes[i] = words >> (40 - 8 * i);
    if (!check_crc(fich.bytes)) return std::nullopt;
    return fich;
}

void add_field(std::string& text, const char* key, std::span<const uint8_t> field) {
    while (!field.empty() && field.front() == ' ') field = field.subspan(1);
    while (!field.empty() && field.back() == ' ') field = field.first(field.size() - 1);
    if (field.empty()) return;
    for (uint8_t c : field)
        if (c < ' ' || c > '~') return;
    text += key;
    text.append(reinterpret_cast<const char*>(field.data()), field.size());
}

void add_destination(std::string& text, const Fich& f, std::span<const uint8_t> field) {
    if (f.cm() == 1) {
        add_field(text, " dst-id=", field.first(5));
        add_field(text, " src-id=", field.subspan(5));
    } else if (f.cm() != 2) {
        add_field(text, " dst=", field);
    }
}

class Ysf final : public Decoder {
public:
    explicit Ysf(Sink sink) : sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (!sink_.report) return;
        for (int16_t sample : pcm) {
            filter_sum_ += sample - filter_[filter_pos_];
            filter_[filter_pos_] = sample;
            if (++filter_pos_ == filter_.size()) filter_pos_ = 0;
            track_sync(tick);
            if (collecting_) {
                if (tick == next_center_) collect(tick, filter_sum_);
                // The sample timestamp denotes the last sample in the five-sample sum.
                // Wait for the end of the last symbol before publishing the frame.
                if (index_ == fich_symbols + body_symbols && tick == next_center_ + 2) {
                    report();
                    collecting_ = false;
                }
            }
            ++tick;
        }
    }

    void finish() override {} // A truncated frame cannot publish metadata.

private:
    static constexpr int window_samples = sync_symbols * samples_per_symbol;
    struct Phase {
        std::array<int, sync_symbols> samples{};
        int64_t squares = 0;
        int sum = 0;
    };
    struct Sync {
        int64_t end = 0;
        double score = 0, offset = 0, inv_step = 0;
    };

    void track_sync(int64_t tick) {
        auto& p = phases_[phase_];
        const int old = p.samples[head_];
        p.samples[head_] = filter_sum_;
        p.sum += filter_sum_ - old;
        p.squares += int64_t(filter_sum_) * filter_sum_ - int64_t(old) * old;
        const int first = (head_ + 1) % sync_symbols;
        if (++phase_ == samples_per_symbol) {
            phase_ = 0;
            head_ = first;
        }
        if (count_ < window_samples) ++count_;
        if (collecting_ || count_ < window_samples - 2) return;

        const int64_t variance = sync_symbols * p.squares - int64_t(p.sum) * p.sum;
        if (variance > 0) {
            int dot = 0;
            for (int i = 0; i < sync_symbols - first; ++i) dot += p.samples[first + i] * sync_levels[i];
            for (int i = 0; i < first; ++i) dot += p.samples[i] * sync_levels[sync_symbols - first + i];
            const int cov = sync_symbols * dot - p.sum * sync_sum;
            const double score = (double(cov) * cov) / (double(variance) * sync_variance);
            const double step = double(cov) / sync_variance;
            // Match all four levels after fitting offset, deviation and polarity to sync.
            // Without a CRC-valid FICH this candidate never produces a report.
            if (score >= 0.82 && std::abs(step) >= 5 && score > best_.score) {
                if (!best_.score) choose_at_ = tick + samples_per_symbol / 2;
                best_ = {tick, score, (p.sum - step * sync_sum) / sync_symbols, 16.0 / step};
            }
        }
        if (best_.score && tick == choose_at_) {
            collecting_ = true;
            next_center_ = best_.end + samples_per_symbol;
            frame_start_ = best_.end - (sync_symbols - 1) * samples_per_symbol - 7;
            index_ = 0;
        }
    }

    void collect(int64_t tick, int sample) {
        const double soft = (sample - best_.offset) * best_.inv_step;
        const auto symbol = static_cast<int8_t>(std::lround(std::clamp(soft, -64.0, 64.0)));
        if (index_ < fich_symbols) {
            header_[index_] = symbol;
            if (++index_ == fich_symbols) {
                fich_ = decode_fich(header_);
                if (!fich_) {
                    collecting_ = false;
                    best_.score = 0;
                }
            }
        } else {
            body_[index_++ - fich_symbols] = symbol;
        }
        if (index_ < fich_symbols + body_symbols) next_center_ = tick + samples_per_symbol;
    }

    template<size_t N>
    auto data_channel(int width, int offset) const {
        auto bytes = viterbi<N>([&](size_t i) { return body_[(i / width) * 72 + offset + i % width]; });
        constexpr size_t length = N / 8 - 2;
        std::optional<std::array<uint8_t, length>> out;
        if (check_crc(bytes)) {
            out.emplace();
            for (size_t i = 0; i < length; ++i) (*out)[i] = bytes[i] ^ whitening[i];
        }
        return out;
    }

    static void add_csd(std::string& text, const Fich& f, std::span<const uint8_t> csd, int part) {
        if (part == 0) {
            add_destination(text, f, csd.first(10));
            add_field(text, " src=", csd.subspan(10));
        } else if (part == 1) {
            add_field(text, " down=", csd.first(10));
            add_field(text, " up=", csd.subspan(10));
        } else {
            add_field(text, " down-id=", csd.first(5));
            add_field(text, " up-id=", csd.subspan(5, 5));
            add_field(text, " voip-id=", csd.subspan(10, 5));
            add_field(text, " rem-src-id=", csd.subspan(15));
        }
    }

    void append_callsigns(std::string& text, const Fich& f) const {
        if (f.cs() != 2) return;
        if (f.fi() == 0 || f.fi() == 2 || (f.fi() == 1 && f.dt() == 1 && f.fn() == 0)) {
            if (const auto csd = data_channel<180>(36, 0)) add_csd(text, f, *csd, 0);
            if (const auto csd = data_channel<180>(36, 36)) add_csd(text, f, *csd, 1);
        } else if (f.fi() == 1 && f.fn() <= f.ft()) {
            const int fn = f.fn();
            if (f.dt() == 0 && fn <= 2) {
                if (const auto csd = data_channel<180>(36, 0)) add_csd(text, f, *csd, fn);
            } else if (f.dt() == 2 && fn <= 5) {
                if (const auto csd = data_channel<100>(20, 0)) {
                    const std::span<const uint8_t> field = *csd;
                    switch (fn) {
                    case 0: add_destination(text, f, field); break;
                    case 1: add_field(text, " src=", field); break;
                    case 2: add_field(text, " down=", field); break;
                    case 3: add_field(text, " up=", field); break;
                    case 4:
                        add_field(text, " down-id=", field.first(5));
                        add_field(text, " up-id=", field.subspan(5));
                        break;
                    case 5:
                        add_field(text, " voip-id=", field.first(5));
                        add_field(text, " rem-src-id=", field.subspan(5));
                        break;
                    }
                }
            } else if (f.dt() == 1 && fn == 1) {
                if (const auto csd = data_channel<180>(36, 0)) add_csd(text, f, *csd, 2);
            } else if (f.dt() == 3 && fn == 0 && f.ft() == 1) {
                // Voice FR subheader carries the only CSD3, all in the first 180 dibits.
                if (const auto csd = data_channel<180>(72, 0)) add_csd(text, f, *csd, 2);
            }
        }
    }

    void report() {
        constexpr const char* frames[] = {"header", "communications", "terminator", "test"};
        constexpr const char* modes[] = {"V/D1", "Data FR", "V/D2", "Voice FR"};
        constexpr const char* calls[] = {"group", "radio-id", "reserved", "individual"};
        const Fich& f = *fich_;
        std::string text;
        text.reserve(192);
        text += frames[f.fi()];
        text += ' ';
        text += modes[f.dt()];
        text += " frame=" + std::to_string(f.fn()) + '/' + std::to_string(f.ft());
        text += " block=" + std::to_string(f.bn()) + '/' + std::to_string(f.bt());
        text += " call=";
        text += calls[f.cm()];
        text += " cs=" + std::to_string(f.cs());
        text += f.narrow() ? " deviation=narrow" : " deviation=wide";
        text += " route=" + std::to_string(f.mr());
        text += f.voip() ? " path=internet" : " path=local";
        text += f.squelch() ? " sql=on" : " sql=off";
        text += " code=" + std::to_string(f.sc());
        append_callsigns(text, f);
        sink_.report({frame_start_ / 4, "YSF", std::move(text), std::nullopt});
        best_.score = 0;
    }

    Sink sink_;
    // Five central samples per symbol average away short impulses. Search all
    // ten phases afresh each frame, so drift does not accumulate across frames.
    std::array<int16_t, 5> filter_{};
    size_t filter_pos_ = 0;
    int filter_sum_ = 0;
    std::array<Phase, samples_per_symbol> phases_{};
    int phase_ = 0, head_ = 0, count_ = 0;
    Sync best_;
    int64_t choose_at_ = 0, frame_start_ = 0, next_center_ = 0;
    bool collecting_ = false;
    size_t index_ = 0;
    std::array<int8_t, fich_symbols> header_;
    std::array<int8_t, body_symbols> body_;
    std::optional<Fich> fich_;
};
} // namespace

std::unique_ptr<Decoder> ysf(Config, Sink sink) { return std::make_unique<Ysf>(std::move(sink)); }
} // namespace zdx::hf
