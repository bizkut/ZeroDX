#pragma once
#include "core/discovery.hpp"
#include "core/multi.hpp"

namespace zdx {
inline constexpr int split_center=14086000;
inline constexpr int split_rate=48000;
struct LiveHooks {
    std::function<void(int64_t,int)> stream;
    ChannelSink decoded;
};
void run_multi(const Receiver&,unsigned mask,LiveHooks,std::stop_token);
std::vector<Receiver> multi_receivers(const Request&,const std::vector<Receiver>&);
void decode_stream(unsigned mask,LiveHooks,std::stop_token,const std::function<void(IqSink)>& receive,
                   std::function<int64_t()> now_ms);
}
