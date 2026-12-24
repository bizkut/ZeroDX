#include "rtl_tcp.hpp"
#include "net.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

namespace zdx {
namespace {
void set(Tcp& tcp, uint8_t id, uint32_t value) {
    const std::array<uint8_t, 5> cmd{id, uint8_t(value >> 24), uint8_t(value >> 16),
                                     uint8_t(value >> 8), uint8_t(value)};
    tcp.write(cmd);
}

uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
} // namespace

void receive_rtl_tcp(const std::string& host, int port, const RtlConfig& config,
                     IqSink sink, unsigned reconnects) {
    uint32_t sequence = 0;
    for (unsigned attempt = 0;; ++attempt) {
        try {
            Tcp tcp(host, port);
            std::array<uint8_t, 12> header;
            tcp.read_exact(header);
            if (std::memcmp(header.data(), "RTL0", 4))
                throw std::runtime_error("invalid rtl_tcp header (expected RTL0)");
            auto gains = be32(header.data() + 8);
            std::cerr << "rtl_tcp tuner=" << be32(header.data() + 4) << " gains=" << gains
                      << "; tuning requested, protocol has no acknowledgement\n";
            constexpr uint32_t fc0013 = 3;
            auto gain = config.gain_tenths;
            if (!gain && gains && be32(header.data() + 4) == fc0013) gain = config.fc0013_gain_tenths;
            if (!gains && gain)
                throw std::runtime_error("rtl_tcp tuner reports no manual gains");
            set(tcp, 0x02, config.rate);
            set(tcp, 0x05, config.ppm);
            set(tcp, 0x09, config.direct);
            if (!config.direct) {
                set(tcp, 0x03, gain.has_value());
                if (gain) set(tcp, 0x04, *gain);
            }
            set(tcp, 0x01, config.center_hz);
            // Start a new byte-pair assembler on reconnect. Drop the first
            // quarter second of queued samples after each tuning request.
            RtlBytes pairs([&](uint32_t, double rate, std::span<const IQ> samples) {
                return sink(sequence++, rate, samples);
            });
            size_t discard = 2 * (config.rate / 4);
            std::array<uint8_t, 16384> buffer;
            for (;;) {
                size_t n = tcp.read(buffer);
                size_t skip = std::min(discard, n);
                discard -= skip;
                if (!pairs.push({buffer.data() + skip, n - skip}, config.rate)) return;
            }
        } catch (const TransportError& e) {
            if (attempt >= reconnects) throw;
            ++sequence; // invalidate FIR, sample clock and unfinished decode window
            std::cerr << "rtl_tcp: " << e.what() << "; reconnecting\n";
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }
}
} // namespace zdx
