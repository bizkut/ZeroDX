#include "core/listen.hpp"
#include "core/kiwi/kiwi.hpp"
#include "core/net.hpp"
#include "core/rtl_tcp.hpp"
#include "core/rtl_usb.hpp"
#include "core/spy.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <tuple>

namespace zdx {
namespace {
// The carrier and selected sideband(s) must fit after any upconversion.
// A saved Spy profile with no advertised bandwidth negotiates it at connect.
const char* incompatible(const Receiver& r,Tuning t,DataTap tap) {
    const int rate=listen_rate(t,tap);
    if (!r.available) return "Receiver unavailable";
    const auto [low,high]=t.passband();
    if (!tunable(r,low,high)) return "Receiver does not cover the listening passband";
    switch (r.source) {
    case Source::Kiwi: case Source::KiwiIQ:
        // The negotiated +/-5 kHz IQ passband covers every AM/SSB cut but no
        // FM channel.
        return t.fm()?"KiwiSDR IQ is too narrow for FM":nullptr;
    case Source::Spy:
        if (r.public_directory) {
            if (!r.idle || r.capacity!=1) return "Need an idle single-client receiver";
            if (!r.can_control.value_or(false)) return "Public receiver does not allow full control";
        }
        if ((r.public_directory || r.bandwidth) && r.bandwidth<rate)
            return "SpyServer bandwidth does not cover the full listening passband";
        return nullptr;
    case Source::Usb: case Source::RtlTcp:
        if (rtl_native_only(r) && t.dial<rtl_native_low) return "RTL receiver has no verified HF coverage";
        if (r.rtl.rate<10000 || r.rtl.rate>sample_rate*256) return "Incompatible RTL sample rate";
        if (t.fm() && r.rtl.rate<uint32_t(rate)) return "RTL sample rate too low for FM";
        if (r.rtl.direct<0 || r.rtl.direct>2) return "Invalid RTL direct sampling mode";
        if (r.offset<0) return "RTL tuner frequency out of range";
        return nullptr;
    default: return "Unsupported listening source";
    }
}
}

bool listen_compatible(const Receiver& r,Tuning t,DataTap tap) { return t.valid() && !incompatible(r,t,tap); }

std::vector<Receiver> listen_receivers(const Request& req,const std::vector<Receiver>& receivers,Tuning t,DataTap tap) {
    std::vector<Receiver> out;
    if (!t.valid()) return out;
    for (const auto& r:receivers) {
        if ((!req.locked.empty() && req.locked!=r.id) || (!req.region.empty() && req.region!=r.region)) continue;
        if (req.policy==Policy::LocalOnly && r.source!=Source::Usb) continue;
        if (req.policy==Policy::RemoteOnly && r.source==Source::Usb) continue;
        if (!incompatible(r,t,tap)) out.push_back(r);
    }
    auto priority=[&](const Receiver& r){
        const bool local=req.policy==Policy::PreferLocal && r.source==Source::Usb;
        const auto cost=r.source==Source::Usb || r.source==Source::RtlTcp ? r.rtl.rate : sample_rate;
        return std::tuple{!local,!r.favorite,r.public_directory,cost};
    };
    std::ranges::stable_sort(out,{},priority);
    return out;
}

void run_listen(const Receiver& r,Tuning tuning,SessionHooks hooks,std::stop_token stop,const std::atomic<bool>* squelch,
                DataTap tap) {
    if (!tuning.valid()) throw std::invalid_argument("Invalid listening tuning");
    if (r.source==Source::Replay) throw std::invalid_argument("Listening requires a live source");
    if (auto reason=incompatible(r,tuning,tap)) throw std::runtime_error(reason);
    if (stop.stop_requested()) return;
    TcpStopScope tcp_stop(stop,r.public_directory);
    // An RTL tuned exactly to an NFM channel puts its DC spike on the
    // carrier, where it holds the squelch open. Tune above the channel and
    // shift it back digitally. A broadcast station on the center decodes no
    // RDS at any stream rate; 250 kHz beside it, 77 of 77 groups (FC0013).
    // SpyServer tunes digitally itself.
    const bool rtl=r.source==Source::Usb || r.source==Source::RtlTcp;
    const int shift=rtl && tuning.demod==Demod::NFM?int(std::min<uint32_t>(r.rtl.rate/4,100000)):
                    rtl && tuning.demod==Demod::WFM?250000:rtl?rtl_shift(r.rtl.rate):0;
    std::optional<uint32_t> next,next_data;
    ListenOptions options{hooks.status,r.itu_region,squelch,shift,hooks.data?tap:DataTap::None,{}};
    if (options.tap!=DataTap::None)
        options.data=[&](uint32_t seq,int64_t tick,std::span<const int16_t> pcm){
            const bool first=next_data!=seq;
            next_data=seq+1u;
            return !stop.stop_requested() && hooks.data(tick,pcm,first);
        };
    ListenDemod demod(tuning,[&](uint32_t seq,int64_t tick,std::span<const int16_t> pcm){
        const bool first=next!=seq;
        next=seq+1u;
        return !stop.stop_requested() && (!hooks.samples || hooks.samples(tick,pcm,first));
    },std::move(options));
    using namespace std::chrono;
    using Ticks=duration<int64_t,std::ratio<1,sample_rate>>;
    std::optional<std::pair<uint32_t,int64_t>> gps; // a KiwiSDR packet's trusted GPS time
    auto sink=[&](uint32_t seq,double rate,std::span<const IQ> iq){
        if (stop.stop_requested()) return false;
        if (!std::isfinite(rate) || rate<10000) throw std::runtime_error("Bad IQ sample rate");
        // The demodulator anchors this estimate only on a new segment.
        auto tick=gps && gps->first==seq ? duration_cast<Ticks>(nanoseconds(gps->second)).count() :
                  duration_cast<Ticks>(system_clock::now().time_since_epoch()).count()-
                  std::llround(iq.size()*double(sample_rate)/rate);
        return demod.push(seq,rate,tick,iq);
    };
    const auto port=[&](int fallback){return r.port?r.port:fallback;};
    try {
        if (r.source==Source::Kiwi || r.source==Source::KiwiIQ) {
            const char* password=std::getenv("ZERODX_KIWI_PASSWORD");
            receive_kiwi_iq({r.host,port(8073),tuning.dial,password?password:""},sink,
                            [&gps](uint32_t seq,int64_t utc_ns){ gps.emplace(seq,utc_ns); });
        } else if (r.source==Source::Spy) {
            receive_spy(r.host,port(5555),tuning.dial,sink,listen_rate(tuning,tap),r.public_directory);
        } else {
            auto rtl=r.rtl;
            rtl.center_hz=uint32_t(tuning.dial)+uint32_t(r.offset)+uint32_t(shift);
            // Room for a broadcast station 250 kHz beside the center.
            // On 11 stations, strong and weak, an FC0013 decoded as much RDS or
            // more at 5.8 dB than with automatic gain.
            if (tuning.demod==Demod::WFM) {
                rtl.rate=std::max(rtl.rate,960000u);
                rtl.fc0013_gain_tenths=58;
            }
            if (r.source==Source::Usb) receive_usb(r.host,rtl,sink);
            else receive_rtl_tcp(r.host,port(1234),rtl,sink,0);
        }
    } catch (const TransportCancelled&) {
        if (!stop.stop_requested()) throw;
    }
}
}
