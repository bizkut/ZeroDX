#pragma once
#include "core/discovery.hpp"
#include "core/multi.hpp"

namespace zdx {
inline constexpr int split_rate=48000;
// The source delivers IQ slower than real time (measured live: public
// SpyServers sending 21 or 12 of a claimed 48-57 kS/s). Another receiver may
// work, so Automatic tries the next one.
struct SlowSource : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// JS8 channels (Normal, Slow, Fast, Turbo) in a channel mask. Each JS8
// decoder holds the upstream modem's buffers for every speed: about 45 MB.
// On the Cardputer (353 MB, about 120 MB free with ZeroDX open) live Multi
// allows one at a time: 4 channels peak at 66 MB, 4 + one more JS8 at 108 MB.
inline constexpr unsigned multi_js8_mask=(1u<<1)|(1u<<4)|(1u<<5)|(1u<<6);
inline constexpr int multi_js8_max=1;
struct LiveHooks {
    std::function<void(int64_t,int)> stream;
    ChannelSink decoded;
};
void run_multi(const Receiver&, const MultiBand&, unsigned mask, LiveHooks, std::stop_token);
std::vector<Receiver> multi_receivers(const Request&, const std::vector<Receiver>&, const MultiBand&);
void decode_stream(const MultiBand&, unsigned mask, LiveHooks, std::stop_token,
                   const std::function<void(IqSink)>& receive, std::function<int64_t()> now_ms);
}
