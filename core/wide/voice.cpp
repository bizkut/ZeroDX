#include "wide.hpp"
#include "core/dv/ambe.hpp"
#include "core/dv/dmr.hpp"
#include "core/dv/dstar.hpp"
#include "core/m17/receiver.hpp"
#include "core/slots.hpp"
#include <stdexcept>

namespace zdx::hf {
namespace {
// The existing receivers own all framing, FEC and clear-voice checks. Only
// validated speech crosses into the monitor, and never two DMR slots at once.
class Speech final : public Decoder {
public:
    Speech(Config config, Sink sink) : sink_(std::move(sink)), slot_(config.slot),
        output_([this](int64_t, auto samples, bool) { sink_.audio(samples); }) {
        if (config.kind==Kind::Dmr) {
            dmr_.emplace([this](const DmrCall& call,uint64_t tick,auto pcm) {
                if (slot_ && call.slot != slot_) return;
                if (!selected_) selected_=call.slot;
                if (*selected_ != call.slot) return;
                if (previous_!=call) {
                    previous_=call;
                    auto label=call.slot ? "TS"+std::to_string(call.slot) : "MS";
                    report("DMR",label+" CC="+std::to_string(call.color)+" SRC="+std::to_string(call.source)+
                           (call.group ? " TG=" : " DST=")+std::to_string(call.destination),origin_+tick);
                }
                play(pcm);
            });
        } else if (config.kind==Kind::Dstar) {
            ambe_.emplace();
            dstar_.emplace([this](const DStarCall& call,const std::array<uint8_t,9>& data) {
                if (call.my!=source_) { ambe_->reset(); source_=call.my; }
                auto text="MY="+call.my+" YOUR="+call.your+" RPT1="+call.rpt1+" RPT2="+call.rpt2+" "+call.text;
                if (text!=last_) { last_=text; report("D-STAR",std::move(text),now_); }
                std::array<int16_t,160> pcm;
                ambe_->dstar(data,pcm);
                play(pcm);
            });
        } else if (config.kind==Kind::M17) {
            m17_.emplace([this](const M17Call& call,uint16_t number,auto pcm) {
                auto text=call.source+" -> "+call.destination+" CAN="+std::to_string(call.can)+" Codec2="+std::to_string(call.bitrate);
                if (!number || text!=last_) { last_=text; report("M17",std::move(text),now_); }
                play(pcm);
            });
        } else throw std::invalid_argument("Unknown voice decoder");
    }
    void push(int64_t tick,std::span<const int16_t> pcm) override {
        if (!started_) { origin_=tick; started_=true; }
        now_=tick;
        if (dmr_) dmr_->push(pcm);
        else if (dstar_) dstar_->push(pcm);
        else m17_->push(pcm);
    }
    void finish() override {
        if (!voice_ && sink_.status) sink_.status("No clear voice frames");
        if (tail_) output_.push(sequence_,8000,0,{&*tail_,1},true);
    }
private:
    void report(const char* protocol,std::string text,int64_t tick) {
        if (sink_.report) sink_.report({tick/4,protocol,std::move(text),{}});
    }
    void play(std::span<const int16_t> pcm) {
        voice_=true;
        if (!sink_.audio || pcm.empty()) return;
        // Retain one sample to flush the converter with the real last sample.
        if (tail_) output_.push(sequence_++,8000,0,{&*tail_,1});
        if (pcm.size()>1) output_.push(sequence_++,8000,0,pcm.first(pcm.size()-1));
        tail_=pcm.back();
    }
    Sink sink_;
    int slot_;
    Slots output_;
    std::optional<int16_t> tail_;
    uint32_t sequence_=0;
    bool voice_=false,started_=false;
    int64_t now_=0, origin_=0;
    std::optional<int> selected_;
    std::optional<DmrCall> previous_;
    std::string last_,source_;
    std::optional<AmbeVoice> ambe_;
    std::optional<DmrReceiver> dmr_;
    std::optional<DStarReceiver> dstar_;
    std::optional<M17Receiver> m17_;
};
}
std::unique_ptr<Decoder> voice(Config config,Sink sink) { return std::make_unique<Speech>(config,std::move(sink)); }
}
