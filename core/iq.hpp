#pragma once

#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace zdx {

using IQ = std::complex<float>;
using IqSink = std::function<bool(uint32_t seq, double rate, std::span<const IQ> iq)>;

struct RtlConfig {
    uint32_t center_hz;
    uint32_t rate;
    int ppm;
    int direct;
    std::optional<int> gain_tenths;
    // Used on an FC0013 tuner in place of automatic gain.
    std::optional<int> fc0013_gain_tenths{};
};

// The transport delivers unsigned I then Q. A TCP segment can end between them.
class RtlBytes {
public:
    explicit RtlBytes(IqSink sink);
    bool push(std::span<const uint8_t> data, double rate);
    void finish() const;
private:
    IqSink sink_;
    uint32_t sequence_ = 0;
    std::optional<uint8_t> i_;
    std::vector<IQ> block_;
};

// Input centered at the RF dial; output USB PCM16 at 12 kHz. An output
// discontinuity is signaled by a skipped sequence number, as on Kiwi audio.
class UsbDemod {
public:
    using Sink = std::function<bool(uint32_t seq, int64_t tick, std::span<const int16_t> pcm)>;
    explicit UsbDemod(Sink sink);
    ~UsbDemod();
    bool push(uint32_t seq, double rate, int64_t first_tick, std::span<const IQ> iq);
    void finish();
    void reset();
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace zdx
