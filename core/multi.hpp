#pragma once
#include "core/types.hpp"
#include <array>
#include <filesystem>
#include <stop_token>

namespace zdx {
struct Channel { Mode mode; const char* name; int dial; };
inline constexpr size_t multi_channel_count=7;
// Channel order and mask bits are shared by every band: FT8, JS8 Normal,
// FT4, WSPR, JS8 Slow, JS8 Fast, JS8 Turbo.
struct MultiBand {
    const char* name;
    int center;
    std::array<Channel,multi_channel_count> channels;
};
inline constexpr std::array<MultiBand,3> multi_bands{{
    {"20 m",14086000,{{
        {Mode::FT8,"ft8",14074000}, {Mode::JS8,"js8",14078000},
        {Mode::FT4,"ft4",14080000}, {Mode::WSPR,"wspr",14095600},
        {Mode::JS8Slow,"js8slow",14078000}, {Mode::JS8Fast,"js8fast",14078000},
        {Mode::JS8Turbo,"js8turbo",14078000}
    }}},
    {"40 m",7060000,{{
        {Mode::FT8,"ft8",7074000}, {Mode::JS8,"js8",7078000},
        {Mode::FT4,"ft4",7047500}, {Mode::WSPR,"wspr",7038600},
        {Mode::JS8Slow,"js8slow",7078000}, {Mode::JS8Fast,"js8fast",7078000},
        {Mode::JS8Turbo,"js8turbo",7078000}
    }}},
    {"30 m",10136000,{{
        {Mode::FT8,"ft8",10136000}, {Mode::JS8,"js8",10130000},
        {Mode::FT4,"ft4",10140000}, {Mode::WSPR,"wspr",10138700},
        {Mode::JS8Slow,"js8slow",10130000}, {Mode::JS8Fast,"js8fast",10130000},
        {Mode::JS8Turbo,"js8turbo",10130000}
    }}}
}};
struct MultiInput {
    std::filesystem::path path;
    int rate, center;
    int64_t start_ms;
    unsigned mask = 1; // bit i selects band.channels[i]
    size_t band = 0;   // index into multi_bands
};
struct ChannelStats {
    size_t slots = 0, messages = 0;
    int64_t pcm_samples = 0;
};
struct MultiStats {
    std::array<ChannelStats,multi_channel_count> channel{};
    double seconds = 0, worst_load = 0; // capture duration, max fraction of real-time budget used
};
// Callbacks serialized on the caller thread. Throw on incomplete coverage,
// sample loss or overload. A cancelled replay must not be treated as accepted.
using ChannelSink = std::function<void(const Channel&,int64_t slot_tick,const Messages&)>;
MultiStats replay_channels(const MultiInput&, ChannelSink, std::stop_token stop = {},
                           std::function<void(int)> progress = {});
}
