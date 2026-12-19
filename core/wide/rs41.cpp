#include "core/wide/wide.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <utility>

namespace zdx::hf {
namespace {
// Frame layout, 4800 Bd NRZ and whitening mask: rs1729/RS, rs41/rs41.txt.
// Sync below is in arrival order, i.e. each of 10 B6 CA 11 22 96 12 F8
// is sent least-significant bit first. The whitening origin is byte zero.
constexpr uint64_t Sync = 0x086d53884469481full;
constexpr size_t SyncBytes = 8, TypeByte = 56, ShortFrame = 320, LongFrame = 518;
constexpr std::array<uint8_t, 64> Whitening{
    0x96, 0x83, 0x3e, 0x51, 0xb1, 0x49, 0x08, 0x98, 0x32, 0x05, 0x59, 0x0e, 0xf9, 0x44, 0xc6, 0x26,
    0x21, 0x60, 0xc2, 0xea, 0x79, 0x5d, 0x6d, 0xa1, 0x54, 0x69, 0x47, 0x0c, 0xdc, 0xe8, 0x5c, 0xf1,
    0xf7, 0x76, 0x82, 0x7f, 0x07, 0x99, 0xa2, 0x2c, 0x93, 0x7c, 0x30, 0x63, 0xf5, 0x10, 0x2e, 0x61,
    0xd0, 0xbc, 0xb4, 0xb6, 0x06, 0xaa, 0xf4, 0x23, 0x78, 0x6e, 0x3b, 0xae, 0xbf, 0x7b, 0x4c, 0xc1
};

uint16_t u16(const uint8_t* p) {
    return uint16_t(p[0] | (p[1] << 8));
}

uint32_t u32(const uint8_t* p) {
    return u16(p) | (uint32_t(u16(p + 2)) << 16);
}

uint16_t crc16(std::span<const uint8_t> bytes) {
    uint16_t crc = 0xffff;
    for (const auto b : bytes) {
        crc ^= uint16_t(b) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = uint16_t((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

struct FrameId {
    std::array<char, 8> serial{};
    uint16_t number = 0, week = 0;
    uint32_t tow = 0;
    bool operator==(const FrameId&) const = default;
};

bool valid_serial(const std::array<char, 8>& serial) {
    // Vaisala RS41 Serial Number: YWWDxxxx, with an ISO week and weekday.
    if (serial[0] < 'A' || serial[0] > 'Z' ||
        !std::all_of(serial.begin() + 1, serial.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    const int week = 10 * (serial[1] - '0') + serial[2] - '0';
    return week >= 1 && week <= 53 && serial[3] >= '1' && serial[3] <= '7';
}

constexpr int64_t WeekMs = 604'800'000;

// IS-GPS-200: GPS time is continuous from 1980-01-06 and equals TAI - 19 s.
// IERS Leap_Second.dat (Bulletin C 72, expires 2027-06-28): UTC midnights
// following each positive leap since the GPS epoch, in Modified Julian Days.
// The index counts GPS-UTC seconds before that midnight. Past the table's
// validity horizon the full GPS week/TOW remains usable, but UTC is unknown.
void format_utc(char (&out)[32], const FrameId& id) {
    using namespace std::chrono;
    constexpr auto gps_epoch = sys_days{1980y / January / 6};
    constexpr auto expiration = sys_days{2027y / June / 28};
    constexpr std::array leap_mjd{
        44786, 45151, 45516, 46247, 47161, 47892, 48257, 48804, 49169,
        49534, 50083, 50630, 51179, 53736, 54832, 56109, 57204, 57754
    };
    constexpr int gps_epoch_mjd = 44244;
    const auto gps_ms = milliseconds{id.week * WeekMs + id.tow};
    seconds correction{0};
    bool leap = false;
    for (const int mjd : leap_mjd) {
        const auto first = days{mjd - gps_epoch_mjd} + correction;
        if (gps_ms < first) break;
        if (gps_ms < first + seconds{1}) {
            leap = true;
            break;
        }
        ++correction;
    }
    const auto utc = gps_epoch + gps_ms - correction - (leap ? seconds{1} : seconds{0});
    const auto day = floor<days>(utc);
    if (day >= expiration) {
        std::snprintf(out, sizeof(out), "unknown");
        return;
    }
    const year_month_day date{day};
    const hh_mm_ss time{utc - day};
    std::snprintf(out, sizeof(out), "%04d-%02u-%02uT%02d:%02d:%02d.%03dZ",
                  int(date.year()), unsigned(date.month()), unsigned(date.day()),
                  int(time.hours().count()), int(time.minutes().count()),
                  leap ? 60 : int(time.seconds().count()), int(time.subseconds().count()));
}

struct Geodetic { double lat, lon, alt; };

std::optional<Geodetic> position(std::span<const uint8_t> data) {
    // GPS3 is a NAV-SOL-style result; don't map a solution without enough
    // satellites for a 3D GPS fix. GPS has 32 PRNs.
    if (data[18] < 4 || data[18] > 32) return std::nullopt;
    const double x = std::bit_cast<int32_t>(u32(data.data())) * 0.01;
    const double y = std::bit_cast<int32_t>(u32(data.data() + 4)) * 0.01;
    const double z = std::bit_cast<int32_t>(u32(data.data() + 8)) * 0.01;
    constexpr double a = 6'378'137.0, f = 1.0 / 298.257223563, b = a * (1 - f);
    constexpr double e2 = f * (2 - f), rad_to_deg = 180.0 / std::numbers::pi;
    constexpr double min_height = -1'000, max_height = 80'000;
    const double p2 = x*x + y*y, radius2 = p2 + z*z;
    if (radius2 < (b + min_height) * (b + min_height) ||
        radius2 > (a + max_height) * (a + max_height)) return std::nullopt;

    // Solve z = p*tan(lat) - e²*N*sin(lat) on WGS-84 (ESA Navipedia,
    // Ellipsoidal and Cartesian Coordinates Conversion). Project the height
    // onto the surface normal instead of dividing by cos(lat) near a pole.
    const double p = std::sqrt(p2);
    double lat = std::atan2(z, p * (1 - e2));
    for (int i = 0; i < 5; ++i) {
        const double s = std::sin(lat);
        const double next = std::atan2(z + e2 * a * s / std::sqrt(1 - e2*s*s), p);
        if (std::abs(next - lat) < 1e-13) break;
        lat = next;
    }
    const double s = std::sin(lat), c = std::cos(lat);
    const double alt = p*c + z*s - a * std::sqrt(1 - e2*s*s);
    if (alt < min_height || alt > max_height) return std::nullopt;
    // At an exact pole all longitudes represent the same point.
    return Geodetic{lat * rad_to_deg, p == 0 ? 0.0 : std::atan2(y, x) * rad_to_deg, alt};
}

class Rs41 final : public Decoder {
public:
    explicit Rs41(Sink sink) : sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (!sink_.report) return;
        for (const int16_t value : pcm) sample(tick++, value);
    }

    void finish() override {} // EOF is not a frame delimiter.

private:
    void sample(int64_t tick, int16_t value) {
        sum_ += int(value) - smooth_[smooth_at_];
        smooth_[smooth_at_] = value;
        if (++smooth_at_ == smooth_.size()) smooth_at_ = 0;
        const float level = float(sum_);
        // Leaky tone extremes track discriminator offset without assuming
        // equal runs of mark and space in each window.
        upper_ = level > upper_ ? level : upper_ + (level - upper_) * (1.0f / 256);
        lower_ = level < lower_ ? level : lower_ + (level - lower_) * (1.0f / 256);
        const float centered = level - (upper_ + lower_) * 0.5f;
        const float hysteresis = (upper_ - lower_) * (1.0f / 16);
        to_center_ -= 1;
        if ((high_ && centered < -hysteresis) || (!high_ && centered > hysteresis)) {
            high_ = !high_;
            // Transition should be half a symbol before the nearest decision.
            // Track phase quickly and baud/sample-rate skew more slowly.
            const float half = period_ * 0.5f;
            float error = half - to_center_;
            if (error > half) error -= period_;
            else if (error < -half) error += period_;
            to_center_ += 0.36f * error;
            period_ = std::clamp(period_ + 0.012f * error, 9.4f, 10.6f);
        }
        if (to_center_ <= 0) {
            to_center_ += period_;
            bit(tick - 2, centered > 0); // Five-tap smoother has two samples of delay.
        }
    }

    void bit(int64_t tick, bool high) {
        shift_ = (shift_ << 1) | high;
        centers_[center_at_] = tick;
        center_at_ = (center_at_ + 1) % centers_.size();
        if (shift_bits_ < 64) ++shift_bits_;
        if (shift_bits_ == 64) {
            const int errors = std::popcount(shift_ ^ Sync);
            // Keep searching during capture so a truncated burst cannot hide
            // the next burst. The CRC-checked block chain still gates output.
            if (errors <= 2 || errors >= 62) {
                start_ = centers_[center_at_] - 5;
                inverse_ = errors >= 62;
                at_ = SyncBytes;
                expected_ = 0;
                part_ = part_bits_ = 0;
                return;
            }
        }
        if (!at_) return;
        if (high != inverse_) part_ |= uint8_t(1u << part_bits_);
        if (++part_bits_ != 8) return;
        const uint8_t byte = part_ ^ Whitening[at_ % Whitening.size()];
        part_ = part_bits_ = 0;
        frame_[at_++] = byte;
        if (at_ == TypeByte + 1) {
            if (byte == 0x0f) expected_ = ShortFrame;
            else if (byte == 0xf0) expected_ = LongFrame;
            else at_ = 0;
        } else if (at_ == expected_) {
            at_ = 0;
            decode(std::span(frame_).first(expected_));
        }
    }

    void decode(std::span<const uint8_t> frame) {
        FrameId id;
        std::span<const uint8_t> gps3;
        bool got_status = false, got_time = false;
        // This decoder does not repair Reed-Solomon errors. Require the
        // complete declared frame and every block's payload CRC, including
        // the padding; never pick up isolated blocks by scanning for IDs.
        for (size_t p = TypeByte + 1; p < frame.size();) {
            if (frame.size() - p < 4) return;
            const uint8_t type = frame[p], length = frame[p + 1];
            if (length > frame.size() - p - 4) return;
            const auto bytes = frame.subspan(p + 2, length);
            p += length + 4;
            if (crc16(bytes) != u16(frame.data() + p - 2)) return;
            switch (type) {
            case 0x79: // STATUS: frame number, serial, and calibration fragment.
                if (got_status || length != 40) return;
                got_status = true;
                id.number = u16(bytes.data());
                std::copy_n(bytes.begin() + 2, id.serial.size(), id.serial.begin());
                if (!valid_serial(id.serial)) return;
                break;
            case 0x7c: // GPS1 (RXM-RAW): full week, millisecond time of week.
                if (got_time || length != 30) return;
                got_time = true;
                id.week = u16(bytes.data());
                id.tow = u32(bytes.data() + 2);
                if (id.week == 0 || id.week > 0x7fff || id.tow >= WeekMs) return;
                break;
            case 0x7b: // GPS3 (NAV-SOL): ECEF position/velocity and SV count.
                if (!gps3.empty() || length != 21) return;
                gps3 = bytes;
                break;
            case 0x78: case 0x80: // Encrypted payloads.
                return;
            case 0x76: // Terminal zero padding, when present.
                if (p != frame.size() || std::any_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b != 0; }))
                    return;
                break;
            default: break; // Unused but CRC-checked telemetry (PTU, GPS2, AUX ...).
            }
        }
        if (!got_status || !got_time || gps3.empty()) return;
        if (std::find(seen_.begin(), seen_.end(), id) != seen_.end()) return;
        const auto fix = position(gps3);
        if (!fix) return;
        seen_[seen_at_] = id;
        seen_at_ = (seen_at_ + 1) % seen_.size();

        char utc[32], text[208];
        format_utc(utc, id);
        std::snprintf(text, sizeof(text), "%.8s frame %u GPS week %u TOW %u ms UTC %s "
                      "lat %.6f lon %.6f alt %.2f m WGS84 ellipsoid (%u SV)",
                      id.serial.data(), unsigned(id.number), unsigned(id.week), unsigned(id.tow), utc,
                      fix->lat, fix->lon, fix->alt, unsigned(gps3[18]));
        sink_.report({start_ / 4, "RS41", text,
                      Fix{fix->lat, fix->lon, std::string(id.serial.begin(), id.serial.end())}});
    }

    Sink sink_;
    std::array<int16_t, 5> smooth_{};
    int sum_ = 0;
    size_t smooth_at_ = 0;
    float upper_ = 0, lower_ = 0, period_ = 10, to_center_ = 5;
    bool high_ = false;
    std::array<int64_t, 64> centers_{};
    size_t center_at_ = 0;
    uint64_t shift_ = 0;
    int64_t start_ = 0;
    int shift_bits_ = 0;
    bool inverse_ = false;
    std::array<uint8_t, LongFrame> frame_{};
    size_t at_ = 0, expected_ = 0;
    uint8_t part_ = 0, part_bits_ = 0;
    std::array<FrameId, 32> seen_{};
    size_t seen_at_ = 0;
};
} // namespace

std::unique_ptr<Decoder> rs41(Config, Sink sink) {
    return std::make_unique<Rs41>(std::move(sink));
}
} // namespace zdx::hf
