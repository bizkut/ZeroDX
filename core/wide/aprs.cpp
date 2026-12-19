#include "core/wide/wide.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace zdx::hf {
namespace {
// TAPR AX.25 v2.2 §3 (HDLC framing, addresses, FCS) and APRS 1.0.1
// chapters 3, 6, 8, 11 and 20 (UI frames and uncompressed positions).
constexpr size_t address_size = 7;
constexpr size_t max_addresses = 2 + 8;
constexpr size_t max_info = 256;
constexpr int samples_per_bit = 10;

bool digit(char c) { return c >= '0' && c <= '9'; }
bool upper(char c) { return c >= 'A' && c <= 'Z'; }

int decimal(std::string_view s) {
    int value = 0;
    for (char c : s) {
        if (!digit(c)) return -1;
        value = value * 10 + (c - '0');
    }
    return value;
}

bool timestamp(std::string_view s) {
    if (s.size() < 7) return false;
    const int a = decimal(s.substr(0, 2));
    const int b = decimal(s.substr(2, 2));
    const int c = decimal(s.substr(4, 2));
    if (a < 0 || b < 0 || c < 0) return false;
    if (s[6] == 'h') return a < 24 && b < 60 && c < 60;
    return (s[6] == 'z' || s[6] == '/') && a >= 1 && a <= 31 && b < 24 && c < 60;
}

std::optional<double> coordinate(std::string_view s, size_t degree_digits, int limit,
                                 char positive, char negative) {
    const int degrees = decimal(s.substr(0, degree_digits));
    const int minutes = decimal(s.substr(degree_digits, 2));
    const int fraction = decimal(s.substr(degree_digits + 3, 2));
    const char hemisphere = s.back();
    if (s[degree_digits + 2] != '.' || (hemisphere != positive && hemisphere != negative) ||
        degrees < 0 || degrees > limit || minutes < 0 || minutes >= 60 || fraction < 0 ||
        (degrees == limit && (minutes != 0 || fraction != 0))) return std::nullopt;
    const double value = degrees + (100 * minutes + fraction) / 6000.0;
    return hemisphere == negative ? -value : value;
}

std::optional<Fix> position(std::string_view info, std::string_view source) {
    std::string_view id = source;
    switch (info.front()) {
        case '!': case '=':
            info.remove_prefix(1);
            break;
        case '/': case '@':
            if (!timestamp(info.substr(1))) return std::nullopt;
            info.remove_prefix(8);
            break;
        case ';': // A killed object is not a position update.
            if (info.size() < 11 || info[10] != '*' || !timestamp(info.substr(11))) return std::nullopt;
            id = info.substr(1, 9);
            if (const auto end = id.find_last_not_of(' '); end != std::string_view::npos)
                id = id.substr(0, end + 1);
            else return std::nullopt;
            info.remove_prefix(18);
            break;
        case ')': {
            const auto name_end = info.find_first_of("!_", 1);
            if (name_end < 4 || name_end > 10 || info[name_end] != '!') return std::nullopt;
            id = info.substr(1, name_end - 1);
            if (id.find_first_not_of(' ') == std::string_view::npos) return std::nullopt;
            info.remove_prefix(name_end + 1);
            break;
        }
        default:
            return std::nullopt;
    }
    if (info.size() < 19) return std::nullopt;
    const char table = info[8];
    if (table != '/' && table != '\\' && !digit(table) && !upper(table)) return std::nullopt;
    if (info[18] < '!' || info[18] > '~') return std::nullopt;
    const auto lat = coordinate(info.substr(0, 8), 2, 90, 'N', 'S');
    const auto lon = coordinate(info.substr(9, 9), 3, 180, 'E', 'W');
    // APRS uses 0,0 when there is no position; never plot that sentinel.
    if (!lat || !lon || (*lat == 0 && *lon == 0)) return std::nullopt;
    return Fix{*lat, *lon, std::string(id)};
}

struct Address {
    std::array<char, 6> call;
    size_t length = 0;
    unsigned ssid;

    bool read(const uint8_t* bytes) {
        for (size_t i = 0; i < call.size(); ++i) {
            const char c = static_cast<char>(bytes[i] >> 1);
            if ((bytes[i] & 1) || (c != ' ' && (length != i || (!upper(c) && !digit(c)))))
                return false;
            if (c != ' ') call[length++] = c;
        }
        ssid = (bytes[6] >> 1) & 15;
        return length != 0;
    }

    void append(std::string& text) const {
        text.append(call.data(), length);
        if (!ssid) return;
        text += '-';
        if (ssid >= 10) text += '1';
        text += static_cast<char>('0' + ssid % 10);
    }
};

bool check_fcs(std::span<const uint8_t> frame) {
    uint16_t crc = 0xffff;
    for (uint8_t byte : frame) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i)
            crc = static_cast<uint16_t>((crc >> 1) ^ (crc & 1 ? 0x8408 : 0));
    }
    return crc == 0xf0b8; // Reflected CRC-16/X.25 residue including both wire FCS octets.
}

// The 10-sample window spans one Bell 202 symbol. For each tone, project
// onto centered, orthonormal sine/cosine axes (insensitive to phase and DC).
// The even and odd axes need only half a window's taps by symmetry.
struct Tone {
    std::array<float, samples_per_bit / 2> even, odd;

    explicit Tone(double hz) {
        constexpr double center = (samples_per_bit - 1) * 0.5;
        float dc = 0;
        for (size_t i = 0; i < even.size(); ++i) {
            const auto a = (center - i) * (2 * std::numbers::pi / 12000) * hz;
            even[i] = static_cast<float>(std::cos(a));
            odd[i] = static_cast<float>(std::sin(a));
            dc += even[i];
        }
        dc /= even.size();
        float esq = 0, osq = 0;
        for (size_t i = 0; i < even.size(); ++i) {
            even[i] -= dc;
            esq += even[i] * even[i];
            osq += odd[i] * odd[i];
        }
        const float eg = 1 / std::sqrt(2 * esq), og = 1 / std::sqrt(2 * osq);
        for (size_t i = 0; i < even.size(); ++i) {
            even[i] *= eg;
            odd[i] *= og;
        }
    }
};

class Aprs final : public Decoder {
public:
    explicit Aprs(Sink sink) : sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (!sink_.report) return;
        for (int16_t sample : pcm) receive(static_cast<float>(sample), tick++);
    }

    void finish() override {} // EOF cannot delimit a packet; only an on-air flag can.

private:
    void receive(float sample, int64_t tick) {
        static const Tone mark(1200), space(2200);
        // Mirrored ring gives contiguous FIR input without shifting the window.
        samples_[write_] = samples_[write_ + samples_per_bit] = sample;
        if (++write_ == samples_per_bit) write_ = 0;
        if (fill_ < samples_per_bit && ++fill_ < samples_per_bit) return;
        const auto* window = samples_.data() + write_;
        float mcos = 0, msin = 0, scos = 0, ssin = 0;
        for (size_t i = 0; i < mark.even.size(); ++i) {
            const float left = window[i], right = window[samples_per_bit - 1 - i];
            const float even = left + right, odd = left - right;
            mcos += even * mark.even[i];
            msin += odd * mark.odd[i];
            scos += even * space.even[i];
            ssin += odd * space.odd[i];
        }
        const float m = mcos * mcos + msin * msin, s = scos * scos + ssin * ssin;
        const int tone = s > m;
        const float energy = tone ? s : m;
        // An NRZI zero has a tone edge. The discriminator sees it near the
        // middle of the FIR window; confirm it on a second sample before
        // nudging the symbol phase. Sample near the end of the original symbol,
        // once the FIR window is predominantly filled with its tone.
        phase_ += sample_phase;
        if (tone == candidate_ && tone != stable_ && energy > 0) {
            if (stable_ >= 0) {
                constexpr int edge_phase = bit_phase - 3 * sample_phase / 2;
                int error = phase_ - edge_phase;
                if (error >= bit_phase / 2) error -= bit_phase;
                else if (error < -bit_phase / 2) error += bit_phase;
                phase_ -= error / (in_frame_ ? 4 : 2);
            }
            stable_ = tone;
        }
        candidate_ = tone;
        if (phase_ < bit_phase) return;
        phase_ -= bit_phase;

        // Compare against AC power, not a fixed amplitude threshold. A
        // near-silent window after a carrier drop is not a closing flag bit.
        float sum = 0, sumsq = 0;
        for (int i = 0; i < samples_per_bit; ++i) {
            const float x = window[i] - window[0];
            sum += x;
            sumsq += x * x;
        }
        if (energy <= 0 || energy < 0.48f * (sumsq - sum * sum / samples_per_bit) ||
            energy < last_energy_ / 64) {
            last_energy_ = 0;
            last_tone_ = stable_ = candidate_ = -1;
            in_frame_ = false;
            raw_count_ = 0;
            return;
        }
        last_energy_ = energy;
        if (last_tone_ >= 0) raw_bit(tone == last_tone_, tick);
        last_tone_ = tone;
    }

    void raw_bit(bool bit, int64_t tick) {
        // Delay destuffing by eight bits so that neither the initial zero nor
        // the ones of a closing flag can become frame data.
        if (raw_count_ == 8) {
            if (in_frame_) data_bit((raw_ & 0x80) != 0);
        } else ++raw_count_;
        raw_ = static_cast<uint8_t>((raw_ << 1) | bit);
        if (raw_count_ != 8 || raw_ != 0x7e) return;
        if (in_frame_ && bits_ == 0 && ones_ != 5) report();
        in_frame_ = true; // The same flag may open the next packet.
        raw_count_ = 0;
        size_ = 0;
        byte_ = bits_ = ones_ = 0;
        start_ = tick - 8 * samples_per_bit + 1;
    }

    void data_bit(bool bit) {
        if (bit) {
            if (++ones_ > 5) { in_frame_ = false; return; } // Invalid stuffing or abort.
            byte_ |= 1u << bits_;
        } else {
            const bool stuffed = ones_ == 5;
            ones_ = 0;
            if (stuffed) return;
        }
        if (++bits_ != 8) return;
        if (size_ == frame_.size()) { in_frame_ = false; return; }
        frame_[size_++] = static_cast<uint8_t>(byte_);
        byte_ = bits_ = 0;
    }

    void report() const {
        constexpr size_t overhead = 4; // Control, PID, FCS (2 bytes).
        if (size_ < 2 * address_size + overhead + 1 || !check_fcs(std::span(frame_).first(size_))) return;
        std::array<Address, max_addresses> addresses;
        size_t offset = 0, count = 0, last_used = max_addresses;
        bool more = true;
        for (; more && count < addresses.size() && offset + address_size + overhead < size_;
             ++count, offset += address_size) {
            if (!addresses[count].read(frame_.data() + offset)) return;
            const uint8_t ssid = frame_[offset + address_size - 1];
            if (count >= 2 && (ssid & 0x80)) last_used = count;
            more = !(ssid & 1);
        }
        if (more || count < 2 || frame_[offset] != 0x03 || frame_[offset + 1] != 0xf0) return;
        const auto size = size_ - offset - overhead;
        if (size > max_info) return;
        std::string_view info(reinterpret_cast<const char*>(frame_.data() + offset + 2), size);
        // TNCs may terminate human-readable payloads with CR/LF. Don't emit
        // binary, control characters, or empty payloads to a text consumer.
        while (!info.empty() && (info.back() == '\r' || info.back() == '\n')) info.remove_suffix(1);
        if (info.empty() || !std::all_of(info.begin(), info.end(), [](char c) { return c >= ' ' && c <= '~'; }))
            return;
        std::string text;
        text.reserve(count * 11 + 1 + info.size());
        addresses[1].append(text);
        auto fix = position(info, text);
        text += '>';
        addresses[0].append(text);
        for (size_t i = 2; i < count; ++i) {
            text += ',';
            addresses[i].append(text);
            if (i == last_used) text += '*';
        }
        text += ':';
        text += info;
        sink_.report({start_, "APRS", std::move(text), std::move(fix)});
    }

    static constexpr int sample_phase = 256;
    static constexpr int bit_phase = samples_per_bit * sample_phase;
    Sink sink_;
    std::array<float, 2 * samples_per_bit> samples_;
    int write_ = 0, fill_ = 0, phase_ = 0;
    int candidate_ = -1, stable_ = -1, last_tone_ = -1;
    float last_energy_ = 0;
    std::array<uint8_t, max_addresses * address_size + max_info + 4> frame_;
    size_t size_ = 0;
    unsigned byte_ = 0, bits_ = 0, ones_ = 0, raw_count_ = 0;
    uint8_t raw_ = 0;
    bool in_frame_ = false;
    int64_t start_ = 0;
};
} // namespace

std::unique_ptr<Decoder> aprs(Config, Sink sink) { return std::make_unique<Aprs>(std::move(sink)); }
} // namespace zdx::hf
