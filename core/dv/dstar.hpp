#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace zdx {

struct DStarCall {
    std::string my, your, rpt1, rpt2, text;
};

// One receiver per channel. Input: 48 kHz flat-discriminator (FM detector)
// samples at 4800 baud GMSK. Output: one 9-byte D-STAR DV AMBE payload per
// clear voice frame, in transmission order, with the metadata known then.
class DStarReceiver {
public:
    using Sink = std::function<void(const DStarCall&, const std::array<uint8_t, 9>&)>;
    explicit DStarReceiver(Sink sink);
    ~DStarReceiver();
    DStarReceiver(const DStarReceiver&) = delete;
    DStarReceiver& operator=(const DStarReceiver&) = delete;
    void push(std::span<const int16_t> samples);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace zdx
