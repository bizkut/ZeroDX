#pragma once
#include "core/hf/replay.hpp"

namespace zdx::hf {
// One centered channel per file. Interleaved unsigned 8-bit I,Q, even-sized
// blocks. Output audio, if any, is mono PCM16 at 12 kHz. Report ticks use the
// 12 kHz clock relative to start_tick. Discard all state on discontinuity.
class IQDecoder {
public:
    virtual ~IQDecoder() = default;
    virtual void push(std::span<const uint8_t> cu8) = 0;
    virtual void finish() = 0;
};
std::unique_ptr<IQDecoder> analog(Config config, int rate, int64_t start_tick, Sink sink);
std::unique_ptr<IQDecoder> adsb(Config config, int rate, int64_t start_tick, Sink sink);
std::unique_ptr<IQDecoder> ism(Config config, int rate, int64_t start_tick, Sink sink);
// Mono 12 kHz audio; push() tick is the first sample timestamp.
std::unique_ptr<Decoder> aprs(Config config, Sink sink);
std::unique_ptr<Decoder> acars(Config config, Sink sink);
// Flat discriminator at exactly 48 kHz. push() tick here is in 48 kHz input
// ticks (advances by pcm.size()); divide by 4 for Sink.report timestamps.
std::unique_ptr<Decoder> ais(Config config, Sink sink);
std::unique_ptr<Decoder> rs41(Config config, Sink sink);
std::unique_ptr<Decoder> pocsag(Config config, Sink sink);
std::unique_ptr<Decoder> flex(Config config, Sink sink);
std::unique_ptr<Decoder> ysf(Config config, Sink sink);
std::unique_ptr<Decoder> voice(Config config, Sink sink);
void iq_replay(const Input&, Metadata&, Sink, std::stop_token, std::function<void(int)> progress);
void validate_rf(Kind kind, int hz);
}
