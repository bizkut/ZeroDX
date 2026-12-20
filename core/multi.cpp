#include "core/multi.hpp"
#include "core/multi_limits.hpp"
#include "core/live_multi.hpp"
#include "core/ftx/ftx.hpp"
#include "core/iq.hpp"
#include "core/js8/js8.hpp"
#include "core/slots.hpp"
#include "core/wspr/wspr.hpp"

#include "core/live_multi.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <optional>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace zdx {
namespace {
using Clock=std::chrono::steady_clock;
using namespace multi_detail;

struct Result {
    int64_t tick;
    size_t index;
    Messages messages;
    double load=0;
};

// Own the completed PCM independently of the channel's next slot. Include
// dispatch latency, but not time spent waiting for the caller to collect it.
std::future<Result> start_wspr(Slot slot,size_t index,int dial) {
    return std::async(std::launch::async,[slot=std::move(slot),index,dial,start=Clock::now()] {
        auto messages=decode_wspr(slot.samples,slot.start/sample_rate,dial);
        const double work=std::chrono::duration<double>(Clock::now()-start).count();
        return Result{slot.start,index,std::move(messages),
                      deadline_load(work,double(slot_samples(Mode::WSPR))/sample_rate)};
    });
}

// One bounded job per active channel per deadline, not a queue of work that
// might silently discard old slots when the decoder falls behind. The FIR/SRC
// delay can move a slot into the next window; EOF may then finish a second one.
class Pipeline {
    const size_t index;
    const Channel& channel;
    const int rate,offset;
    const int64_t first;
    const std::complex<double> step;
    ChannelStats& stats;
    std::optional<Js8Decoder> js8;
    std::optional<int64_t> previous;
    std::array<Slot,2> ready;
    size_t count=0;
    Slots slots;
    UsbDemod demod;

    void submit(Slot&& slot) {
        if (slot.samples.size()!=size_t(slot_samples(channel.mode)) || !slot_aligned(slot.start,channel.mode) ||
            (previous && !slot_contiguous(*previous,slot.start,channel.mode)))
            throw std::runtime_error("Discontinuous UTC slots");
        if (count==ready.size()) throw std::runtime_error("Channel backlog");
        previous=slot.start;
        ready[count++]=std::move(slot);
    }
public:
    Messages decode(const Slot& slot) {
        const auto utc=slot.start/sample_rate;
        switch (channel.mode) {
        case Mode::FT8: case Mode::FT4: return decode_ftx(channel.mode,slot.samples);
        case Mode::JS8: case Mode::JS8Slow: case Mode::JS8Fast: case Mode::JS8Turbo:
            return js8->decode(slot.samples,utc);
        case Mode::WSPR: return decode_wspr(slot.samples,utc,channel.dial);
        case Mode::CW: throw std::logic_error("CW is not slotted");
        default: break;
        }
        throw std::logic_error("Invalid channel mode");
    }
    Pipeline(size_t i,const MultiBand& band,const MultiInput& input,ChannelStats& stat)
        : Pipeline(i,band,input.rate,input.center,input.start_ms*12,stat) {}
    Pipeline(size_t i,const MultiBand& band,int rate_,int center,int64_t first_tick,ChannelStats& stat)
        : index(i), channel(band.channels[i]), rate(rate_), offset(channel.dial-center),
          first(first_tick), step(std::polar(1.,-2*std::numbers::pi*offset/rate)), stats(stat),
          slots(channel.mode,[this](Slot&& slot){submit(std::move(slot));}),
          demod([this](uint32_t seq,int64_t tick,std::span<const int16_t> pcm){
              if (tick!=first+stats.pcm_samples) throw std::runtime_error("Channel sample clock gap");
              slots.push(seq,sample_rate,tick,pcm);
              if (slots.gaps()) throw std::runtime_error("Channel sequence gap");
              stats.pcm_samples+=int64_t(pcm.size());
              return true;
          }) {
        if (is_js8(channel.mode)) js8.emplace(channel.mode);
    }
    void push(uint32_t seq,int64_t position,std::span<const IQ> iq,std::span<IQ> scratch) {
        if (offset) {
            // Anchor each block to the absolute sample index. No phase drift
            // across long recordings, no trigonometry in the inner loop.
            const auto phase=((position%rate)*offset)%rate;
            auto lo=std::polar(1.,-2*std::numbers::pi*phase/rate);
            for (size_t i=0;i<iq.size();++i) {
                scratch[i]=iq[i]*IQ(lo);
                lo*=step;
            }
            iq=scratch.first(iq.size());
        }
        demod.push(seq,rate,first,iq);
    }
    void finish(int64_t total) {
        demod.finish();
        if (!sample_count_ok(total,rate,stats.pcm_samples))
            throw std::runtime_error("Channel lost samples: "+std::string(channel.name));
    }
    size_t queued() const { return count; }
    Slot take() {
        if (!count) throw std::logic_error("No ready slot");
        Slot slot=std::move(ready[0]);
        for (size_t i=1;i<count;++i) ready[i-1]=std::move(ready[i]);
        --count;
        return slot;
    }
    Slot take_single() {
        if (count!=1) throw std::runtime_error("WSPR backlog");
        count=0;
        return std::move(ready[0]);
    }
    void process(Result* out) {
        // Preserve JS8 frame order even when the EOF flush yields two slots.
        for (size_t i=0;i<count;++i) {
            out[i]={ready[i].start,index,decode(ready[i])};
            ready[i]={};
        }
        count=0;
    }
};
} // namespace

MultiStats replay_channels(const MultiInput& input,ChannelSink sink,std::stop_token stop,
                           std::function<void(int)> progress) {
    using namespace multi_detail;
    const auto check_stop=[&]{ if (stop.stop_requested()) throw std::runtime_error("Channel replay cancelled"); };
    check_stop();
    if (input.band>=multi_bands.size()) throw std::invalid_argument("Unknown multi band");
    const auto& band=multi_bands[input.band];
    if (!input.mask || input.mask>=(1u<<band.channels.size())) throw std::invalid_argument("Select at least one channel");
    if (input.rate<12000 || input.rate>3072000 || input.center<=0)
        throw std::invalid_argument("Set actual IQ rate and RF center");
    if (input.start_ms<0 || input.start_ms>253402300799999LL) throw std::invalid_argument("Invalid UTC start");
    if (!std::filesystem::is_regular_file(input.path)) throw std::invalid_argument("Expected regular CU8 file");
    const auto bytes=std::filesystem::file_size(input.path);
    if (!bytes || bytes%2) throw std::invalid_argument("Need complete I/Q pairs");
    const int64_t total=bytes/2,first=input.start_ms*12;
    const auto at=[&](int64_t ticks) { return __int128(ticks)*input.rate/sample_rate; };
    MultiStats stats;
    stats.seconds=double(total)/input.rate;
    int64_t period=slot_samples(Mode::WSPR);
    std::array<std::optional<Pipeline>,multi_channel_count> pipelines;
    for (size_t i=0;i<band.channels.size();++i) {
        if (!(input.mask&(1u<<i))) continue;
        const auto& channel=band.channels[i];
        if (!covers_channel(input.rate,input.center,channel.dial))
            throw std::invalid_argument(std::string(label(channel.mode))+" needs "+std::to_string(channel.dial-200)+
                                        " to "+std::to_string(channel.dial+3400)+" Hz");
        const int64_t length=slot_samples(channel.mode);
        const auto skip=(length-first%length)%length;
        if (__int128(total)*sample_rate<__int128(skip+length)*input.rate)
            throw std::invalid_argument("No complete UTC slot for "+std::string(label(channel.mode)));
        period=std::min(period,length);
        pipelines[i].emplace(i,band,input,stats.channel[i]);
    }
    std::ifstream file(input.path,std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open IQ recording");
    std::array<uint8_t,16384> buffer;
    std::array<IQ,buffer.size()/2> scratch;
    int64_t position=0;
    RtlBytes reader([&](uint32_t seq,double,std::span<const IQ> iq){
        for (auto& pipe:pipelines) if (pipe) pipe->push(seq,position,iq,scratch);
        position+=int64_t(iq.size());
        return true;
    });
    std::future<Result> wspr;
    auto publish=[&](const Result& row) {
        check_stop();
        stats.worst_load=std::max(stats.worst_load,row.load);
        if (row.load>1) throw std::runtime_error("WSPR missed its 120 s deadline");
        ++stats.channel[row.index].slots;
        stats.channel[row.index].messages+=row.messages.size();
        if (sink) sink(band.channels[row.index],row.tick,row.messages);
        check_stop();
    };
    int last_percent=-1;
    for (int64_t boundary=period-first%period;position<total;boundary+=period) {
        const auto started=Clock::now();
        const auto target=at(boundary);
        const int64_t end=target>=total ? total : int64_t(target);
        // A partial tail can contain the previous window's delayed slot.
        const double budget=target>total ? double(period)/sample_rate : double(end-position)/input.rate;
        while (position<end) {
            check_stop();
            const auto n=2*std::min<int64_t>(end-position,buffer.size()/2);
            if (!file.read(reinterpret_cast<char*>(buffer.data()),n)) throw std::runtime_error("Short IQ read");
            reader.push(std::span(buffer).first(n),input.rate);
            const int percent=int(100.*position/total);
            if (progress && percent!=last_percent) { progress(percent); last_percent=percent; }
        }
        check_stop();
        if (end==total) {
            reader.finish();
            for (auto& pipe:pipelines) if (pipe) pipe->finish(total);
        }
        // Independent decoders can run concurrently. Their outputs are
        // disjoint; the UI and CLI receive deterministic, serialized callbacks.
        std::array<Result,2*multi_channel_count> results;
        std::array<std::future<void>,multi_channel_count> jobs;
        size_t used=0,njobs=0;
        if (wspr.valid() && wspr.wait_for(std::chrono::seconds(0))==std::future_status::ready)
            publish(wspr.get());
        for (size_t i=0;i<pipelines.size();++i) {
            auto& pipe=pipelines[i];
            if (!pipe || !pipe->queued()) continue;
            if (band.channels[i].mode==Mode::WSPR && period<slot_samples(Mode::WSPR)) {
                // Never queue a second WSPR job. Backpressure here still
                // counts against the fast window, unlike the final EOF drain.
                if (wspr.valid()) publish(wspr.get());
                wspr=start_wspr(pipe->take_single(),i,band.channels[i].dial);
                continue;
            }
            auto* out=results.data()+used;
            used+=pipe->queued();
            jobs[njobs++]=std::async(std::launch::async,&Pipeline::process,&*pipe,out);
        }
        for (size_t i=0;i<njobs;++i) jobs[i].get();
        std::sort(results.begin(),results.begin()+used,[](const Result& a,const Result& b){
            return a.tick!=b.tick ? a.tick<b.tick : a.index<b.index;
        });
        check_stop();
        for (const auto& row:std::span(results).first(used)) publish(row);
        const double work=std::chrono::duration<double>(Clock::now()-started).count();
        stats.worst_load=std::max(stats.worst_load,deadline_load(work,budget));
        if (stats.worst_load>1) throw std::runtime_error("Channel replay missed real-time deadline");
    }
    if (wspr.valid()) publish(wspr.get());
    return stats;
}

void decode_stream(const MultiBand& band,unsigned mask,LiveHooks hooks,std::stop_token stop,
                   const std::function<void(IqSink)>& receive,
                   std::function<int64_t()> now_ms) {
    using namespace multi_detail;
    const auto check_stop=[&]{ if (stop.stop_requested()) throw std::runtime_error("Multi-channel stream cancelled"); };
    check_stop();
    if (!mask || mask>=(1u<<band.channels.size())) throw std::invalid_argument("Select at least one channel");
    if (!receive || !now_ms) throw std::invalid_argument("Expected IQ receiver and arrival clock");
    // Live stream state. The receive contract delivers packets and invokes
    // both callbacks serially on this thread.
    std::array<std::optional<Pipeline>,multi_channel_count> pipelines;
    std::array<ChannelStats,multi_channel_count> live_stats;
    std::array<std::future<Result>,multi_channel_count> jobs;
    std::vector<IQ> scratch;
    std::optional<uint32_t> expected_seq;
    std::optional<int64_t> last_stream_ms, last_now_ms;
    int live_rate=0;
    int64_t first_tick=0, position=0;
    bool started=false;
    auto publish=[&](const Result& row) {
        check_stop();
        if (row.load>1) throw std::runtime_error("Channel slot missed its deadline");
        if (hooks.decoded) hooks.decoded(band.channels[row.index],row.tick,row.messages);
        check_stop();
    };
    auto collect=[&](bool wait_all) {
        std::array<Result,multi_channel_count> done;
        size_t used=0;
        for (size_t i=0;i<jobs.size();++i) {
            if (!jobs[i].valid()) continue;
            if (!wait_all && jobs[i].wait_for(std::chrono::seconds(0))!=std::future_status::ready) continue;
            done[used++]=jobs[i].get();
        }
        std::sort(done.begin(),done.begin()+used,[](const Result& a,const Result& b){
            return a.tick!=b.tick ? a.tick<b.tick : a.index<b.index;
        });
        for (const auto& row:std::span(done).first(used)) publish(row);
    };
    auto spawn=[&](size_t i,bool drain) {
        auto& pipe=*pipelines[i];
        if (!pipe.queued()) return;
        Slot slot=pipe.take();
        if (jobs[i].valid()) {
            if (!drain && jobs[i].wait_for(std::chrono::seconds(0))!=std::future_status::ready)
                throw std::runtime_error("Channel slot missed its deadline");
            publish(jobs[i].get());
        }
        const double budget=double(slot_samples(band.channels[i].mode))/sample_rate;
        Pipeline* target=&pipe;
        jobs[i]=std::async(std::launch::async,
            [target,slot=std::move(slot),i,start=Clock::now(),budget]() mutable {
                auto messages=target->decode(slot);
                const double work=std::chrono::duration<double>(Clock::now()-start).count();
                return Result{slot.start,i,std::move(messages),deadline_load(work,budget)};
            });
    };
    IqSink sink=[&](uint32_t seq,double rate,std::span<const IQ> iq) -> bool {
        if (stop.stop_requested()) return false;
        if (!std::isfinite(rate) || rate<split_rate || rate>3072000 || rate!=std::floor(rate))
            throw std::invalid_argument("Live split needs an integer IQ rate of at least 48 kS/s");
        const int rate_int=static_cast<int>(rate);
        if (iq.empty()) throw std::invalid_argument("Empty live IQ block");
        if (started && rate_int!=live_rate) throw std::runtime_error("Live IQ rate changed");
        if (expected_seq && *expected_seq!=seq) throw std::runtime_error("Live IQ sequence gap");
        const auto now=now_ms();
        if (last_now_ms && now<*last_now_ms) throw std::runtime_error("Live arrival clock moved backwards");
        if (!started) {
            for (size_t i=0;i<band.channels.size();++i) {
                if (!(mask&(1u<<i))) continue;
                if (!covers_channel(rate_int,band.center,band.channels[i].dial))
                    throw std::invalid_argument(std::string(label(band.channels[i].mode))+" does not fit the "+band.name+" split");
            }
            live_rate=rate_int;
            // Anchor the stream clock at the end of the first block's arrival.
            first_tick=now*12-std::llround(double(iq.size())*sample_rate/live_rate);
            for (size_t i=0;i<band.channels.size();++i)
                if (mask&(1u<<i))
                    pipelines[i].emplace(i,band,live_rate,band.center,first_tick,live_stats[i]);
            started=true;
        } else {
            const int64_t end_tick=first_tick+std::llround(double(position+iq.size())*sample_rate/live_rate);
            const int64_t expected_end_ms=int64_t(__int128(end_tick)*1000/sample_rate);
            if (now-expected_end_ms>1000) {
                // Received samples cover less time than has passed: report
                // what arrives per second against what the receiver claims.
                const double seconds=double(now-first_tick/12)/1000;
                const double delivered=seconds>0 ? double(position+int64_t(iq.size()))/seconds : 0;
                char why[96];
                std::snprintf(why,sizeof why,"Receiver sends %.0f of %.0f kS/s: too slow for Multi",
                              delivered/1000,live_rate/1000.0);
                throw SlowSource(why);
            }
        }
        if (hooks.stream && (!last_stream_ms || now-*last_stream_ms>250)) {
            hooks.stream(first_tick+std::llround(double(position)*sample_rate/live_rate),live_rate);
            last_stream_ms=now;
        }
        last_now_ms=now;
        scratch.resize(iq.size());
        for (size_t i=0;i<band.channels.size();++i) {
            if (!(mask&(1u<<i))) continue;
            pipelines[i]->push(seq,position,iq,scratch);
            while (pipelines[i]->queued()) spawn(i,false);
        }
        position+=int64_t(iq.size());
        expected_seq=seq+1u;
        collect(false);
        return !stop.stop_requested();
    };
    receive(sink);
    check_stop();
    if (!started) throw std::runtime_error("Live stream ended without IQ");
    for (size_t i=0;i<band.channels.size();++i)
        if (pipelines[i]) pipelines[i]->finish(position);
    for (size_t i=0;i<band.channels.size();++i)
        while (pipelines[i] && pipelines[i]->queued()) spawn(i,true);
    collect(true);
}
} // namespace zdx
