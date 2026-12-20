#include "spy.hpp"
#include "net.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <utility>
#include <optional>
#include <stdexcept>
#include <vector>

namespace zdx {
namespace {
// SpyServer 2.0 wire layout, as implemented by spyserver_client and SDR++.
constexpr uint32_t protocol = (2u << 24) | 1700;
constexpr size_t max_body = 1u << 20;
constexpr int max_setup_messages = 64;
enum : uint32_t {
    hello = 0, set_setting = 2,
    streaming_mode = 0, streaming_enabled = 1, device_gain = 2,
    iq_format = 100, iq_frequency = 101, iq_decimation = 102, iq_digital_gain = 103,
    airspy_one = 1, airspy_hf = 2, rtlsdr = 3,
    status_stream = 0, iq_stream = 1,
    device_info = 0, client_sync = 1,
    uint8_iq = 100, float_iq = 103,
};

uint32_t word(std::span<const uint8_t> bytes, size_t i) {
    const auto* p = bytes.data() + 4 * i;
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

void put_word(std::span<uint8_t> bytes, size_t i, uint32_t value) {
    for (size_t j = 0; j < 4; ++j) bytes[4 * i + j] = uint8_t(value >> (8 * j));
}

void set(Tcp& tcp, uint32_t setting, uint32_t value, std::optional<Tcp::Deadline> deadline={}) {
    std::array<uint8_t, 16> cmd;
    put_word(cmd, 0, set_setting);
    put_word(cmd, 1, 8);
    put_word(cmd, 2, setting);
    put_word(cmd, 3, value);
    if (deadline) tcp.write(cmd,*deadline);
    else tcp.write(cmd);
}

struct Message {
    uint32_t type, gain_db, stream, seq;
    std::span<const uint8_t> body;
};

Message read_message(Tcp& tcp, std::vector<uint8_t>& buffer) {
    std::array<uint8_t, 20> header;
    tcp.read_exact(header);
    if (word(header, 0) >> 16 != protocol >> 16)
        throw std::runtime_error("unsupported SpyServer protocol version");
    const size_t size = word(header, 4);
    if (size > max_body) throw std::runtime_error("oversized SpyServer message");
    if (buffer.size() < size) buffer.resize(size);
    auto body = std::span(buffer).first(size);
    if (!body.empty()) tcp.read_exact(body);
    const auto type_flags = word(header, 1);
    return {type_flags & 0xffff, type_flags >> 16, word(header, 2), word(header, 3), body};
}

struct Sync {
    bool control;
    uint32_t gain, center, min_center, max_center;
};

Sync parse_sync(std::span<const uint8_t> body) {
    if (body.size() < 36) throw std::runtime_error("short SpyServer client sync");
    return {word(body, 0) != 0, word(body, 1), word(body, 3), word(body, 5), word(body, 6)};
}

void check_window(const Sync& sync, uint32_t center) {
    if (!sync.control && (center < sync.min_center || center > sync.max_center))
        throw std::runtime_error("frequency outside restricted SpyServer IQ tuning window");
}

float sample(std::span<const uint8_t> bytes, size_t width, size_t i, float scale) {
    const auto* p = bytes.data() + width * i;
    switch (width) {
    case 1:
        return (int(p[0]) - 128) * (scale / 128.f);
    case 2: {
        const auto value = uint16_t(uint32_t(p[0]) | uint32_t(p[1]) << 8);
        return std::bit_cast<int16_t>(value) * (scale / 32768.f);
    }
    case 3: {
        const int32_t value = int32_t(p[0]) | int32_t(p[1]) << 8 | int32_t(p[2]) << 16;
        return ((value ^ 0x800000) - 0x800000) * (scale / 8388608.f);
    }
    default: {
        const auto value = std::bit_cast<float>(word(bytes, i));
        if (!std::isfinite(value)) throw std::runtime_error("non-finite SpyServer IQ sample");
        return std::clamp(value * scale, -1.f, 1.f);
    }
    }
}
} // namespace

void receive_spy(const std::string& host, int port, uint32_t center_hz, IqSink sink, int min_rate, bool exclusive,
                 const SpyWindow& window) {
    Tcp tcp(host, port);
    std::array<uint8_t, 18> greeting{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'Z', 'e', 'r', 'o', 'D', 'X'};
    put_word(greeting, 0, hello);
    put_word(greeting, 1, greeting.size() - 8);
    put_word(greeting, 2, protocol);
    tcp.write(greeting);

    std::vector<uint8_t> body;
    std::optional<Sync> sync;
    uint32_t format = 0, decimation = 0, device = 0, max_gain = 0;
    double rate = 0;
    for (int count = 0; count < max_setup_messages && (!rate || !sync); ++count) {
        const auto msg = read_message(tcp, body);
        if (msg.stream != status_stream) continue;
        if (msg.type == device_info) {
            if (msg.body.size() < 48) throw std::runtime_error("short SpyServer device information");
            device = word(msg.body, 0);
            if (!device) throw std::runtime_error("SpyServer has no radio available");
            max_gain = word(msg.body, 6);
            if (center_hz < word(msg.body, 7) || center_hz > word(msg.body, 8))
                throw std::runtime_error("frequency outside SpyServer device tuning range");
            const auto max_rate = word(msg.body, 2);
            const auto max_decimation = word(msg.body, 4);
            decimation = word(msg.body, 10);
            if (decimation > max_decimation || max_decimation >= 32)
                throw std::runtime_error("invalid SpyServer IQ decimation limits");
            rate = std::ldexp(double(max_rate), -int(decimation));
            if (rate < min_rate)
                throw std::runtime_error("SpyServer offers no IQ rate at or above " +
                                         std::to_string(min_rate) + " Hz");
            while (decimation < max_decimation && rate >= 2 * min_rate) {
                ++decimation;
                rate *= 0.5;
            }
            format = word(msg.body, 11);
            if (!format) format = 2; // Prefer signed 16-bit IQ unless the server forces a format.
            if (format > 4) throw std::runtime_error("unsupported forced SpyServer IQ format");
        } else if (msg.type == client_sync) {
            sync = parse_sync(msg.body);
        }
    }
    if (!rate || !sync) throw std::runtime_error("incomplete SpyServer handshake");
    if (window && !sync->control) window(sync->min_center, sync->max_center);
    check_window(*sync, center_hz);
    if (exclusive && !sync->control) throw std::runtime_error("SpyServer control unavailable");
    // Only an exclusively held public receiver can be restored safely.
    // Never reconnect to restore a session whose transport has already closed.
    struct Restore {
        Tcp& tcp;
        uint32_t original;
        bool active=false;
        std::optional<uint32_t> gain; // the server's device gain before ours
        ~Restore() {
            if (!active && !gain) return;
            TcpStopScope cleanup({},true);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(150);
            try {
                if (gain) set(tcp,device_gain,*gain,deadline);
                if (active) set(tcp,iq_frequency,original,deadline);
            } catch (const TransportError&) { /* best effort on the original socket */ }
        }
    } restore{tcp,sync->center};
    set(tcp, streaming_mode, iq_stream);
    // Set the frequency before decimation: SpyServer emits a fresh CLIENT_SYNC
    // for the combined tuning/decimation change.
    set(tcp, iq_frequency, center_hz);
    set(tcp, iq_decimation, decimation);
    // Even with control, a centre outside the range the server reports at
    // full bandwidth is ignored (CB at 27.185 MHz on Airspy One servers whose
    // range starts at 27.4 or 28 MHz; sending it again after decimation did
    // not help). Name that range if the server does not confirm.
    const auto range = std::pair{sync->min_center, sync->max_center};
    // Airspy One and RTL servers leave scaling to the client: without IQ
    // digital gain, decimated samples sit near zero (a forced 8-bit stream
    // quantizes to silence). Start from SDR++'s rule, +3.01 dB per decimation
    // stage plus Airspy One gain headroom, then calibrate on the first blocks.
    // The Airspy HF+ scales its own output and keeps the server's settings.
    const bool scaled = (device == airspy_one || device == rtlsdr) && sync->control;
    int digital = 0, rounds = 0;
    if (scaled) {
        const uint32_t gain = max_gain * 2 / 3;
        if (sync->gain != gain) restore.gain = sync->gain; // shared receiver: put it back on exit
        set(tcp, device_gain, gain);
        digital = int(std::lround(decimation * 3.01)) + (device == airspy_one ? int(max_gain - gain) : 0);
        set(tcp, iq_digital_gain, uint32_t(digital));
    }
    // The reference client sets the format after a retune to solicit CLIENT_SYNC.
    set(tcp, iq_format, format);
    set(tcp, streaming_enabled, 1);

    // The handshake sync may predate this retune. Do not confirm until a fresh
    // matching sync arrives, and discard any stale IQ queued before it.
    bool confirmed = false;
    int unconfirmed = 0;
    std::vector<std::complex<float>> iq;
    // Calibration: measure 50 ms, then drop 50 ms after each change. Its
    // samples never reach the sink, so a session sees one steady level.
    bool calibrating = scaled;
    const auto block = size_t(rate / 20);
    size_t seen = 0, drop = 0;
    double energy = 0;
    for (;;) {
        if (!confirmed && unconfirmed++ == max_setup_messages) {
            if (center_hz < range.first || center_hz > range.second) {
                char text[64]; // fits the Listen line (about 43 characters)
                std::snprintf(text, sizeof text, "SpyServer tunes only %.3f-%.3f MHz", range.first / 1e6,
                              range.second / 1e6);
                throw std::runtime_error(text);
            }
            throw std::runtime_error("SpyServer did not confirm requested IQ frequency");
        }
        const auto msg = read_message(tcp, body);
        if (msg.stream == status_stream && msg.type == client_sync) {
            sync = parse_sync(msg.body);
            restore.active=exclusive && sync->control && sync->center==center_hz &&
                           restore.original && restore.original!=center_hz;
            if (exclusive && !sync->control) throw std::runtime_error("SpyServer control lost");
            check_window(*sync, center_hz);
            if (confirmed && sync->center != center_hz)
                throw std::runtime_error("SpyServer IQ frequency changed during capture");
            confirmed = sync->center == center_hz;
            continue;
        }
        if (msg.type < uint8_iq || msg.type > float_iq) continue;
        if (!confirmed) continue;
        if (msg.stream != iq_stream || msg.type != uint8_iq + format - 1)
            throw std::runtime_error("unexpected SpyServer IQ stream or format");
        const size_t width = format;
        if (msg.body.empty() || msg.body.size() % (2 * width))
            throw std::runtime_error("invalid SpyServer IQ payload size");
        const size_t count = msg.body.size() / (2 * width);
        if (iq.size() < count) iq.resize(count);
        // Undo the server's reported gain, except where we set it ourselves:
        // there the calibrated wire level (about -18 dBFS) is the useful one,
        // and every consumer normalizes (AGC, decoders) or uses ratios (scan).
        const float scale = !scaled && msg.gain_db ? std::pow(10.f, -float(msg.gain_db) / 20.f) : 1.f;
        for (size_t i = 0; i < count; ++i)
            iq[i] = {sample(msg.body, width, 2 * i, scale), sample(msg.body, width, 2 * i + 1, scale)};
        if (calibrating) {
            if (drop) { drop -= std::min(drop, count); continue; }
            for (size_t i = 0; i < count; ++i) energy += std::norm(iq[i]);
            if ((seen += count) < block) continue;
            const double rms = std::sqrt(energy / double(seen));
            seen = 0;
            energy = 0;
            // Aim near -18 dBFS: room for peaks above a resolved noise floor.
            if (rounds < 4 && (rms < 0.05 || rms > 0.4)) {
                digital = std::clamp(digital + int(std::lround(20 * std::log10(0.12 / std::max(rms, 1e-4)))), 0, 120);
                set(tcp, iq_digital_gain, uint32_t(digital));
                ++rounds;
                drop = block;
            } else calibrating = false;
            continue;
        }
        // Preserve the wire sequence, including wrap and gaps; control messages are not IQ.
        if (!sink(msg.seq, rate, std::span(iq).first(count))) return;
    }
}
} // namespace zdx
