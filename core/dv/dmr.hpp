#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace zdx {

struct DmrCall {
    int slot; // 1 or 2 on a repeater; 0 for MS-originated traffic without CACH.
    int color;
    uint32_t source, destination;
    bool group;
    bool operator==(const DmrCall&) const = default;
};

class DmrReceiver {
public:
    // Timestamp in 48 kHz input samples. PCM contains six 60 ms bursts at 8 kHz.
    using Sink = std::function<void(const DmrCall&, uint64_t, std::span<const int16_t>)>;
    explicit DmrReceiver(Sink sink);
    ~DmrReceiver();
    void push(std::span<const int16_t> samples);
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace zdx
