#pragma once

#include "core/iq.hpp"
#include "core/types.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace zdx {

struct KiwiConfig {
    std::string host;
    int port;
    int frequency_hz;
    std::string password;
};

// Where a WebSocket redirect from host:port may lead. The Kiwi password is
// sent after the handshake, so only redirects that keep it with the same
// receiver are followed: a relative path on the same host and port, or
// KiwiSDR's own proxy moving a receiver between proxy servers
// (<id>.proxy.kiwisdr.com to <id>.proxy2.kiwisdr.com, same <id>). Plain
// http:// or ws:// only, no user information. Throws std::runtime_error with
// a user-facing reason otherwise.
struct KiwiRedirect {
    std::string host;
    int port;
    std::string path;
};
KiwiRedirect kiwi_redirect(const std::string& host, int port, std::string_view location);

using AudioSink = std::function<bool(uint32_t seq, double rate, std::span<const int16_t> pcm)>;

// Connects to a KiwiSDR over plain WebSocket (ws://), tunes USB with a
// 100..3100 Hz passband, requests uncompressed mono PCM16 audio, and invokes
// sink for each SND packet. Returns when sink returns false. Throws
// std::runtime_error on connection, handshake, server, protocol, or timeout
// errors, including disconnects.
void receive_kiwi(const KiwiConfig& config, AudioSink sink);

// UTC (ns since the Unix epoch) of an IQ packet's first sample from its SND
// header: GPS solution age in s, GPS seconds of the week, nanoseconds. The
// firmware (rx/rx_sound.cpp) sends zeros in a stream's first packet and when
// the owner withholds timestamps, age 255 without a GPS clock, and caps the
// age at 252, after which the staleness is unknown. GPS time runs 18 s ahead
// of UTC (no leap second since 2017); the week comes from the arrival time.
// Trusted only below the cap and if the packet ends within 5 s of its
// arrival, so a wrong week or offset, or an unsynchronized server, is refused.
std::optional<int64_t> kiwi_gps_utc_ns(uint8_t age, uint32_t gps_sec, uint32_t gps_nsec, size_t samples,
                                       double rate, int64_t arrival_utc_ns);

// Called before sink with the UTC (ns) of a packet's first sample when its
// GPS time is trusted (see kiwi_gps_utc_ns). The stream's first packet, sent
// without a time, is then held one packet and dated from the next.
using KiwiClock = std::function<void(uint32_t seq, int64_t first_sample_utc_ns)>;

// Same connection and cancellation contract as receive_kiwi, with complex
// samples centered on frequency_hz. Forwards the SND sequence and advertised
// sample rate, and with clock the packets' GPS times.
void receive_kiwi_iq(const KiwiConfig& config, IqSink sink, KiwiClock clock = {});

} // namespace zdx
