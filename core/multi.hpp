#pragma once
#include "core/types.hpp"
#include <array>
#include <filesystem>
#include <stop_token>

namespace zdx {
struct Channel { Mode mode; const char* name; int dial; };
inline constexpr std::array<Channel,4> channels20{{
    {Mode::FT8,"ft8",14074000}, {Mode::JS8,"js8",14078000},
    {Mode::FT4,"ft4",14080000}, {Mode::WSPR,"wspr",14095600}
}};
struct MultiInput {
    std::filesystem::path path;
    int rate, center;
    int64_t start_ms;
    unsigned mask = 1; // bit i selects channels20[i]
};
struct ChannelStats {
    size_t slots = 0, messages = 0;
    int64_t pcm_samples = 0;
};
struct MultiStats {
    std::array<ChannelStats,4> channel{};
    double seconds = 0, worst_load = 0; // capture duration, max fraction of real-time budget used
};
// Callbacks serialized on the caller thread. Throw on incomplete coverage,
// sample loss or overload. A cancelled replay must not be treated as accepted.
using ChannelSink = std::function<void(const Channel&,int64_t slot_tick,const Messages&)>;
MultiStats replay_channels(const MultiInput&, ChannelSink, std::stop_token stop = {},
                           std::function<void(int)> progress = {});
}
