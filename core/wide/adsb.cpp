#include "wide.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace zdx::hf {
namespace {
constexpr int iq_rate = 2'000'000;
constexpr int preamble_samples = 16;
constexpr int frame_bits = 112;
constexpr int frame_samples = preamble_samples + 2 * frame_bits;
constexpr unsigned ring_mask = 255;
constexpr int64_t max_pair_age = 10 * iq_rate;
using Frame = std::array<uint8_t, frame_bits / 8>;

// ICAO Annex 10 Vol. IV: Mode S downlink PPM and generator polynomial.
// DF17 uses unoverlaid parity; do not repair or guess bit errors.
bool crc_ok(const Frame& frame) {
    uint32_t remainder = 0;
    for (uint8_t byte : frame) {
        remainder ^= uint32_t(byte) << 16;
        for (int bit = 0; bit < 8; ++bit) {
            remainder <<= 1;
            if (remainder & 0x1000000u) remainder ^= 0x1fff409u;
        }
    }
    return remainder == 0;
}

unsigned field(const Frame& frame, int first, int count) {
    unsigned value = 0;
    for (int bit = first; bit < first + count; ++bit)
        value = (value << 1) | ((frame[bit / 8] >> (7 - bit % 8)) & 1u);
    return value;
}

std::string hex_address(uint32_t address) {
    std::string result(6, '0');
    for (auto digit = result.rbegin(); digit != result.rend(); ++digit) {
        *digit = "0123456789ABCDEF"[address & 15u];
        address >>= 4;
    }
    return result;
}

// ICAO Doc 9871 Appendix A, registers 0,8 (identification) and 0,5 (altitude).
std::string callsign(const Frame& frame) {
    std::string value;
    for (int i = 0; i < 8; ++i) {
        const auto c = field(frame, 40 + 6 * i, 6);
        if (c >= 1 && c <= 26) value += static_cast<char>('A' + c - 1);
        else if (c >= 48 && c <= 57) value += static_cast<char>('0' + c - 48);
        else if (c == 32) value += ' ';
        else return {}; // Reserved character; don't emit a partial identification.
    }
    while (!value.empty() && value.back() == ' ') value.pop_back();
    return value;
}

template<size_t N>
int gray_count(unsigned code, const std::array<int, N>& bit_order) {
    int gray = 0;
    for (int bit : bit_order) gray = (gray << 1) | ((code >> bit) & 1u);
    int count = 0;
    for (; gray; gray >>= 1) count ^= gray;
    return count;
}

// DO-260B §2.2.3.2.3.4: the same 12-bit code is used for pressure altitude
// and GNSS height (HAE). The type code distinguishes the sources, not units.
std::optional<int> altitude_ft(unsigned code) {
    if (!code) return {};
    if (code & 0x10u) {
        const int n = ((code & 0xfe0u) >> 1) | (code & 0x0fu);
        return 25 * n - 1000;
    }
    // Gillham pulse order: D2 D4 A1 A2 A4 B1 B2 B4 | C1 C2 C4.
    const int coarse = gray_count(code, std::array{2, 0, 10, 8, 6, 5, 3, 1});
    int fine = gray_count(code, std::array{11, 9, 7});
    if (fine == 0 || fine == 5 || fine == 6) return {};
    if (fine == 7) fine = 5;
    if (coarse & 1) fine = 6 - fine;
    return 500 * coarse + 100 * fine - 1300;
}

struct Cpr {
    int64_t sample = -1;
    int lat = 0, lon = 0;
};
using Pair = std::array<Cpr, 2>;

constexpr double deg = std::numbers::pi / 180.0;
constexpr double cpr_bins = 131072.0; // 2^17

int positive_mod(int x, int divisor) {
    const int remainder = x % divisor;
    return remainder < 0 ? remainder + divisor : remainder;
}

int longitude_zones(double latitude) {
    const double lat = std::abs(latitude);
    if (lat >= 87.0) return lat == 87.0 ? 2 : 1;
    static const double k = 1.0 - std::cos(std::numbers::pi / 30.0);
    const double c = std::cos(lat * deg);
    const double angle = std::acos(std::clamp(1.0 - k / (c * c), -1.0, 1.0));
    return std::min(59, static_cast<int>(2.0 * std::numbers::pi / angle));
}

struct Position { double lat, lon; };

// ICAO Doc 9871 §C.2.6.7: globally unambiguous airborne CPR.
std::optional<Position> global_cpr(const Pair& pair, int newest) {
    const auto& other = pair[1 - newest];
    if (other.sample < 0 || pair[newest].sample - other.sample > max_pair_age) return {};

    const int j = static_cast<int>(std::floor((59 * pair[0].lat - 60 * pair[1].lat) / cpr_bins + 0.5));
    std::array<double, 2> lat;
    for (int parity = 0; parity < 2; ++parity) {
        auto& y = lat[parity];
        const int zones = 60 - parity;
        y = (360.0 / zones) * (positive_mod(j, zones) + pair[parity].lat / cpr_bins);
        if (y >= 270.0) y -= 360.0;
        if (std::abs(y) > 90.0) return {};
    }
    const int nl = longitude_zones(lat[0]);
    if (nl != longitude_zones(lat[1])) return {};
    const int m = static_cast<int>(std::floor(((nl - 1) * pair[0].lon - nl * pair[1].lon) / cpr_bins + 0.5));
    std::array<double, 2> lon;
    for (int parity = 0; parity < 2; ++parity) {
        auto& x = lon[parity];
        const int zones = std::max(nl - parity, 1);
        x = (360.0 / zones) * (positive_mod(m, zones) + pair[parity].lon / cpr_bins);
        if (x >= 180.0) x -= 360.0;
    }

    // Global CPR assumes the two positions are at most 3 nautical miles apart.
    // Compare haversines to handle the dateline and high latitudes uniformly.
    static const double max_sin = std::sin((3.0 / 60) * deg / 2);
    const double dy = std::sin((lat[0] - lat[1]) * deg / 2);
    const double dx = std::sin((lon[0] - lon[1]) * deg / 2);
    if (dy * dy + std::cos(lat[0] * deg) * std::cos(lat[1] * deg) * dx * dx > max_sin * max_sin)
        return {};
    return Position{lat[newest], lon[newest]};
}

struct Track {
    uint32_t address = 0;
    Pair cpr{};
    int64_t last() const { return std::max(cpr[0].sample, cpr[1].sample); }
};

class Adsb final : public IQDecoder {
    Sink sink_;
    int64_t start_tick_, samples_ = 0, segment_start_ = 0;
    std::array<int, ring_mask + 1> power_{};
    // Four ways per bucket. Replacing the least recent entry bounds work and
    // memory independently of the number of distinct ICAO addresses in a file.
    std::array<std::array<Track, 4>, 256> tracks_{};

    auto& bucket(uint32_t address) { return tracks_[(address * 0x9e3779b1u) >> 24]; }

    Pair& remember(uint32_t address) {
        auto& entries = bucket(address);
        auto* oldest = &entries[0];
        for (auto& entry : entries) {
            if (entry.address == address) return entry.cpr;
            if (!entry.address) {
                oldest = &entry;
                break;
            }
            if (entry.last() < oldest->last()) oldest = &entry;
        }
        *oldest = Track{address, {}};
        return oldest->cpr;
    }

    void forget_position(uint32_t address) {
        for (auto& entry : bucket(address))
            if (entry.address == address) {
                entry.cpr = {};
                return;
            }
    }

    void accept(const Frame& frame, int64_t sample) {
        const auto address = field(frame, 8, 24);
        if (!address || address == 0xffffffu) return;
        const int type = frame[4] >> 3;
        const int64_t tick = start_tick_ + (sample / iq_rate) * sample_rate
                            + (sample % iq_rate) * sample_rate / iq_rate;
        if (type >= 1 && type <= 4) {
            const auto id = callsign(frame);
            if (!id.empty()) sink_.report({tick, "ADS-B", hex_address(address) + " " + id, {}});
            return;
        }
        if (type >= 5 && type <= 8) {
            forget_position(address); // Never pair across a reported ground transition.
            return;
        }
        const bool gnss = type >= 20 && type <= 22;
        if (!gnss && type != 0 && !(type >= 9 && type <= 18)) return;

        const auto altitude_code = field(frame, 40, 12);
        const auto altitude = altitude_ft(altitude_code);
        if (!altitude && (altitude_code || gnss)) return;

        std::optional<Position> position;
        if (type == 0) {
            // With no horizontal position, only the pressure altitude field may be set.
            if (frame[4] || field(frame, 52, 18) || field(frame, 70, 18)) return;
            forget_position(address);
        } else {
            const int odd = field(frame, 53, 1);
            auto& pair = remember(address);
            pair[odd] = {sample, static_cast<int>(field(frame, 54, 17)), static_cast<int>(field(frame, 71, 17))};
            position = global_cpr(pair, odd);
        }
        if (!altitude && !position) return;
        const auto id = hex_address(address);
        Report report{tick, "ADS-B", id, {}};
        if (altitude) {
            report.text += ' ';
            report.text += std::to_string(*altitude);
            report.text += gnss ? " ft GNSS" : " ft baro";
        } else {
            report.text += " airborne position";
        }
        if (position) report.position = Fix{position->lat, position->lon, id};
        sink_.report(std::move(report));
    }

    void try_frame(int64_t start) {
        const unsigned head = static_cast<unsigned>(start);
        const auto p = [this, head](unsigned offset) { return power_[(head + offset) & ring_mask]; };
        // 0.5-us pulses at 0, 1, 3.5 and 4.5 us. Compare all four peaks
        // against the entire quiet mask, using a relative contrast threshold.
        const int p0 = p(0), p2 = p(2), gap1 = p(1);
        if (p0 <= gap1 || p2 <= gap1) return;
        const int p7 = p(7), p9 = p(9), gap8 = p(8);
        if (p7 <= gap8 || p9 <= gap8) return;
        const int peak = std::max({p0, p2, p7, p9});
        const int weak = std::min({p0, p2, p7, p9});
        const int quiet = std::max({gap1, p(3), p(4), p(5), p(6), gap8, p(10), p(11), p(12), p(13), p(14), p(15)});
        const int contrast = weak - quiet;
        if (contrast < std::max(4, peak / 8)) return;
        const int margin = std::max(1, contrast / 8);

        Frame frame{};
        for (unsigned bit = 0; bit < frame_bits; ++bit) {
            const unsigned half = preamble_samples + 2 * bit;
            const int difference = p(half) - p(half + 1);
            if (std::abs(difference) < margin) return; // Neither PPM half wins reliably.
            frame[bit / 8] = static_cast<uint8_t>((frame[bit / 8] << 1) | (difference > 0));
            if (bit == 4 && frame[0] != 17) return;
        }
        if (crc_ok(frame)) accept(frame, start);
    }

public:
    Adsb(int64_t start_tick, Sink sink) : sink_(std::move(sink)), start_tick_(start_tick) {}

    void push(std::span<const uint8_t> cu8) override {
        if (!sink_.report) return;
        for (size_t i = 0; i < cu8.size(); i += 2) {
            const int re = int(cu8[i]) - 128;
            const int im = int(cu8[i + 1]) - 128;
            power_[static_cast<unsigned>(samples_) & ring_mask] = re * re + im * im;
            ++samples_;
            if (samples_ - segment_start_ >= frame_samples) try_frame(samples_ - frame_samples);
        }
    }

    void finish() override {
        segment_start_ = samples_;
        for (auto& entries : tracks_)
            for (auto& entry : entries) entry.address = 0;
    }
};
} // namespace

std::unique_ptr<IQDecoder> adsb(Config, int rate, int64_t start_tick, Sink sink) {
    if (rate != iq_rate) throw std::invalid_argument("ADS-B requires 2000000 complex samples/s");
    return std::make_unique<Adsb>(start_tick, std::move(sink));
}
} // namespace zdx::hf
