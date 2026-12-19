#pragma once

#include "core/iq.hpp"
#include "core/types.hpp"

#include <cstdint>
#include <functional>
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

// Same connection and cancellation contract as receive_kiwi, with complex
// samples centered on frequency_hz. Forwards the SND sequence and advertised
// sample rate; GPS timing is not exposed through IqSink.
void receive_kiwi_iq(const KiwiConfig& config, IqSink sink);

} // namespace zdx
