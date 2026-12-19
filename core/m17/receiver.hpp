#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace zdx {

struct M17Call {
    std::string source, destination;
    int can;
    int bitrate;
};

// One receiver per channel. Input: 48 kHz flat FM discriminator samples.
// Output: 40 ms of 8 kHz speech per clear voice frame, in transmission order.
class M17Receiver {
public:
    using Sink = std::function<void(const M17Call&, uint16_t, std::span<const int16_t>)>;
    explicit M17Receiver(Sink sink);
    ~M17Receiver();
    void push(std::span<const int16_t> samples);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace zdx
