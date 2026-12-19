#include "wide.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace zdx::hf {
namespace {

// ITU-R M.1371, Annex 2: 9600 bit/s GMSK, zero-transition NRZI,
// octets sent LSB first, ISO/IEC 3309 HDLC flags, bit stuffing and FCS.
constexpr int samples_per_bit = 5;
constexpr float half_bit = 0.5f * samples_per_bit;
constexpr unsigned edge_timeout = 9 * samples_per_bit;
constexpr uint8_t flag = 0x7e;
constexpr int normal_scale = 600000;
constexpr int long_range_scale = 600;
constexpr size_t position_bytes = 168 / 8;
constexpr size_t extended_bytes = 312 / 8;
constexpr size_t long_range_bytes = 96 / 8;
constexpr int64_t repeat_window = 3 * 12000;

uint32_t field(std::span<const uint8_t> bytes, unsigned bit, unsigned width) {
    uint32_t value = 0;
    for (; width != 0; --width, ++bit)
        value = (value << 1) | ((bytes[bit / 8] >> (7 - bit % 8)) & 1u);
    return value;
}

int32_t signed_field(std::span<const uint8_t> bytes, unsigned bit, unsigned width) {
    const auto value = static_cast<int32_t>(field(bytes, bit, width));
    const int32_t sign = int32_t{1} << (width - 1);
    return (value ^ sign) - sign;
}

bool good_fcs(std::span<const uint8_t> frame) {
    uint16_t crc = 0xffff;
    for (uint8_t byte : frame) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
    }
    return crc == 0xf0b8; // Residue after the two on-air FCS octets.
}

bool vessel_mmsi(uint32_t id) {
    // ITU-R M.585: MIDxxxxxx (ship) or 98MIDxxxx (associated craft).
    // Check the format, not registration; coast/group/AtoN/distress IDs
    // don't identify a Class A/B vessel for these reports.
    const uint32_t leading = id / 100000000;
    if (leading >= 2 && leading <= 7) return true;
    const uint32_t craft_mid_leading = id / 1000000 % 10;
    return id / 10000000 == 98 && craft_mid_leading >= 2 && craft_mid_leading <= 7;
}

void append_tenths(std::string& text, uint32_t value) {
    text += std::to_string(value / 10);
    text += '.';
    text += static_cast<char>('0' + value % 10);
}

// M.1371-5 Annex 8: messages 1/2/3 (Class A), 18/19 (Class B), and 27 (long
// range). Only 19 carries ship/cargo type in this group of messages.
size_t payload_size(uint32_t type) {
    switch (type) {
    case 1: case 2: case 3: case 18: return position_bytes;
    case 19: return extended_bytes;
    case 27: return long_range_bytes;
    default: return 0;
    }
}

struct Position {
    uint32_t mmsi, type;
    int32_t lon, lat;
    int scale;
    uint32_t sog, cog, heading, second;
    bool older_than_5s;
};

std::optional<Position> position(std::span<const uint8_t> body) {
    const uint32_t type = body.front() >> 2;
    const bool class_a = type >= 1 && type <= 3;
    const bool long_range = type == 27;
    const uint32_t mmsi = field(body, 8, 30);
    if (!vessel_mmsi(mmsi) || (long_range && (body.front() & 3) != 3)) return {};
    const unsigned start = class_a ? 50 : 46; // SOG offset in the normal layouts.
    const Position p = long_range ? Position{
        mmsi, type, signed_field(body, 44, 18), signed_field(body, 62, 17), long_range_scale,
        field(body, 79, 6), field(body, 85, 9), 511, 60, field(body, 94, 1) != 0
    } : Position{
        mmsi, type, signed_field(body, start + 11, 28), signed_field(body, start + 39, 27), normal_scale,
        field(body, start, 10), field(body, start + 66, 12), field(body, start + 78, 9),
        field(body, start + 87, 6), false
    };
    // Distinguish the two explicit unavailable sentinels from reserved or
    // impossible values. Do not turn the sentinels into map coordinates.
    if ((p.lon != 181 * p.scale && (p.lon < -180 * p.scale || p.lon > 180 * p.scale)) ||
        (p.lat != 91 * p.scale && (p.lat < -90 * p.scale || p.lat > 90 * p.scale)) ||
        (p.heading >= 360 && p.heading != 511) ||
        (long_range ? (p.cog >= 360 && p.cog != 511) : p.cog > 3600)) return {};
    return p;
}

Report make_report(int64_t tick, const Position& p, std::span<const uint8_t> body) {
    const bool long_range = p.type == 27;
    Report report{tick, "AIS", "Type " + std::to_string(p.type), {}};
    auto& text = report.text;
    if (long_range) text += " long-range Class A/B";
    else text += p.type <= 3 ? " Class A" : " Class B";
    auto id = std::to_string(p.mmsi);
    text += " MMSI ";
    text += id;
    if (p.lon == 181 * p.scale || p.lat == 91 * p.scale || p.second == 63) {
        text += " position unavailable";
    } else {
        report.position = Fix{static_cast<double>(p.lat) / p.scale,
                              static_cast<double>(p.lon) / p.scale, std::move(id)};
        if (p.older_than_5s) text += " position age >5s";
        if (p.second == 61) text += " manual position";
        if (p.second == 62) text += " estimated by vessel";
    }
    if (p.sog != (long_range ? 63u : 1023u)) {
        text += " SOG ";
        if (long_range) text += std::to_string(p.sog);
        else append_tenths(text, p.sog);
        text += p.sog == 1022 ? "+ kn" : " kn";
    }
    if (p.cog != (long_range ? 511u : 3600u)) {
        text += " COG ";
        if (long_range) text += std::to_string(p.cog);
        else append_tenths(text, p.cog);
        text += " deg";
    }
    if (p.heading != 511) text += " HDG " + std::to_string(p.heading) + " deg";
    if (p.type == 19) {
        const unsigned ship = field(body, 263, 8);
        // Per Annex 8 §3.3.2, some codes within 20–99 are also reserved.
        const unsigned family = ship / 10, cargo = ship % 10;
        if (ship >= 100 && ship < 200) text += " regional ship type " + std::to_string(ship);
        else if ((family == 3 && cargo <= 7) || family == 5 ||
                 (family >= 2 && family <= 9 && family != 3 && (cargo <= 4 || cargo == 9)))
            text += " ship type " + std::to_string(ship);
    }
    if (const unsigned repeat = body.front() & 3u; repeat != 0 && !long_range)
        text += " repeat " + std::to_string(repeat);
    return report;
}

class Ais final : public Decoder {
public:
    explicit Ais(Sink sink) : sink_(std::move(sink)) {}

    void push(int64_t tick, std::span<const int16_t> pcm) override {
        if (!sink_.report) return;
        for (int16_t value : pcm) sample(tick++, value);
    }

    void finish() override {} // The closing flag, not EOF, terminates a frame.

private:
    void sample(int64_t tick, int16_t value) {
        // A short, symmetric discriminator smoother (one input sample of
        // delay) plus a slow AFC/DC estimate. The estimate cannot follow
        // individual symbols and removes the slicer's frequency bias.
        const float smooth = value + 2 * previous_ + older_;
        older_ = previous_;
        previous_ = value;
        const float level = smooth - dc_;
        dc_ += level * (1.0f / 128);

        // The NRZI edges occur at symbol boundaries. Interpolate each zero
        // crossing and pull the free-running clock toward the boundary;
        // decisions occur half a symbol later, in the middle of the eye.
        phase_ += 1;
        if ((level >= 0) != (previous_level_ >= 0)) {
            const float since_edge = level / (level - previous_level_);
            if (without_edge_ == edge_timeout) {
                phase_ = half_bit + since_edge;
                in_frame_ = false;
            } else {
                float error = phase_ - since_edge - half_bit;
                if (error > half_bit) error -= samples_per_bit;
                if (error < -half_bit) error += samples_per_bit;
                phase_ -= error * 0.35f;
            }
            without_edge_ = 0;
        } else if (without_edge_ < edge_timeout) {
            ++without_edge_;
        }
        if (phase_ >= samples_per_bit) {
            phase_ -= samples_per_bit;
            // Use the nearest ADC sample to the decision time. Inversion of
            // discriminator polarity cancels in the NRZI equality test.
            const bool mark = (phase_ > 0.5f ? previous_level_ : level) >= 0;
            bit((tick - 1) / 4, mark == previous_mark_);
            previous_mark_ = mark;
        }
        previous_level_ = level;
    }

    void bit(int64_t tick, bool value) {
        // Hold eight raw bits back so neither flag ever enters the destuffer.
        // On the last bit of the closing flag, the outgoing oldest bit is
        // still the last data/stuff bit and must be consumed first.
        if (in_frame_) {
            if (pending_ == 8) append((recent_ & 0x80) != 0);
            else ++pending_;
        }
        recent_ = static_cast<uint8_t>((recent_ << 1) | value);
        if (recent_ != flag) return;
        if (in_frame_) close();
        start_ = tick;
        bits_ = ones_ = pending_ = 0;
        in_frame_ = true;
    }

    void append(bool value) {
        if (ones_ == 5) {
            if (value) in_frame_ = false; // Stuffed slot was not zero.
            ones_ = 0;
            return;
        }
        if (bits_ == frame_.size() * 8) {
            in_frame_ = false;
            return;
        }
        if (bits_ % 8 == 0) frame_[bits_ / 8] = 0;
        if (value) frame_[bits_ / 8] |= 1u << (bits_ % 8);
        ++bits_;
        ones_ = value ? ones_ + 1 : 0;
    }

    void close() {
        if (bits_ % 8 != 0 || ones_ == 5) return;
        const auto size = bits_ / 8;
        if (size < 3 || size - 2 != payload_size(frame_.front() >> 2)) return;
        const auto frame = std::span(frame_).first(size);
        const auto body = frame.first(size - 2);
        if (!good_fcs(frame)) return;
        const auto parsed = position(body);
        if (parsed && !duplicate(body)) sink_.report(make_report(start_, *parsed, body));
    }

    bool duplicate(std::span<const uint8_t> body) {
        // A repeater can change the repeat counter and thus the FCS. Match
        // logical bytes, not rendered text. Compare with the last emitted
        // report, not the last duplicate, to allow later periodic reports.
        const uint8_t type = body.front() & 0xfc;
        const bool repeated = (body.front() & 3) != 0;
        for (const auto& entry : seen_) {
            if (entry.size != body.size() || entry.body.front() != type) continue;
            const auto age = start_ - entry.tick;
            const auto limit = repeated || entry.repeated ? repeat_window : 12000;
            if (age >= 0 && age < limit &&
                std::equal(body.begin() + 1, body.end(), entry.body.begin() + 1)) return true;
        }
        auto& entry = seen_[next_seen_];
        std::copy(body.begin(), body.end(), entry.body.begin());
        entry.body.front() = type;
        entry.size = body.size();
        entry.tick = start_;
        entry.repeated = repeated;
        next_seen_ = (next_seen_ + 1) % seen_.size();
        return false;
    }

    struct Seen {
        std::array<uint8_t, extended_bytes> body;
        size_t size = 0;
        int64_t tick = 0;
        bool repeated = false;
    };

    Sink sink_;
    int previous_ = 0, older_ = 0;
    float phase_ = 0, dc_ = 0, previous_level_ = 0;
    unsigned without_edge_ = edge_timeout;
    bool previous_mark_ = false, in_frame_ = false;
    uint8_t recent_ = 0;
    unsigned pending_ = 0, ones_ = 0;
    size_t bits_ = 0, next_seen_ = 0;
    int64_t start_ = 0;
    std::array<uint8_t, extended_bytes + 2> frame_{};
    std::array<Seen, 32> seen_{};
};

} // namespace

std::unique_ptr<Decoder> ais(Config, Sink sink) {
    return std::make_unique<Ais>(std::move(sink));
}
} // namespace zdx::hf
