#include "iq.hpp"
#include "types.hpp"
#include "iq_channel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace zdx {

RtlBytes::RtlBytes(IqSink sink) : sink_(std::move(sink)) {}

bool RtlBytes::push(std::span<const uint8_t> data, double rate) {
    auto level = [](uint8_t x) { return (float(x) - 127.5f) / 128; };
    while (!data.empty()) {
        auto part = data.first(std::min<size_t>(data.size(), 16384));
        data = data.subspan(part.size());
        block_.clear();
        block_.reserve((part.size() + 1) / 2);
        if (i_) {
            block_.emplace_back(level(*i_), level(part.front()));
            i_.reset();
            part = part.subspan(1);
        }
        for (size_t j = 0; j + 1 < part.size(); j += 2)
            block_.emplace_back(level(part[j]), level(part[j + 1]));
        if (part.size() % 2) i_ = part.back();
        if (!block_.empty() && !sink_(sequence_++, rate, block_)) return false;
    }
    return true;
}

void RtlBytes::finish() const {
    if (i_) throw std::runtime_error("truncated RTL recording: missing Q byte");
}

using detail::IqChannel;

// Signed frequencies select the sideband before real audio conversion.
IqChannel::Taps IqChannel::bandpass(double low,double high) {
    constexpr double pi = std::numbers::pi;
    Taps taps;
    for (int i = -delay; i <= delay; ++i) {
        double phase = pi * i / delay;
        double window = 0.42 + 0.5 * std::cos(phase) + 0.08 * std::cos(2 * phase);
        double sinc = i ? std::sin(pi * (high - low) * i / sample_rate) / (pi * i)
                        : (high - low) / sample_rate;
        double angle = pi * (high + low) * i / sample_rate;
        taps[delay - i] = IQ(window * sinc * std::cos(angle), window * sinc * std::sin(angle));
    }
    return taps;
}

void IqChannel::reset() {
    expected.reset();
    ++sequence;
    src.reset();
    filled=0;
    discard=delay;
    std::fill_n(filtered.begin(),2*delay,IQ{});
    reset_detector();
}

bool IqChannel::emit(size_t n) {
    const auto skip=std::min(n,discard);
    discard-=skip;
    const auto used=n-skip;
    if (used) detect(filtered.data()+skip,{audio.data(),used});
    std::copy_n(filtered.begin()+n,2*delay,filtered.begin());
    if (used && !sink(sequence++,tick,{audio.data(),used})) return false;
    tick+=used;
    return true;
}

bool IqChannel::convert(bool final) {
    // Both quadratures pass through the same anti-aliasing filter.
    SRC_DATA d{};
    d.data_in=reinterpret_cast<const float*>(input.data());
    d.input_frames=filled;
    d.data_out=reinterpret_cast<float*>(filtered.data()+2*delay);
    d.output_frames=block_size;
    d.end_of_input=final;
    d.src_ratio=sample_rate/rate;
    filled=0;
    do {
        if (auto error=src_process(src.get(),&d)) throw std::runtime_error(src_strerror(error));
        d.data_in+=d.input_frames_used*2;
        d.input_frames-=d.input_frames_used;
        if (d.output_frames_gen && !emit(d.output_frames_gen)) return false;
    } while (d.input_frames || (final && d.output_frames_gen==block_size));
    return true;
}

bool IqChannel::push(uint32_t seq,double input_rate,int64_t first_tick,std::span<const IQ> iq) {
    if (!std::isfinite(input_rate) || input_rate<10000 || input_rate>sample_rate*256)
        throw std::invalid_argument("IQ rate outside 10 kHz..3.072 MHz");
    if (expected && (*expected!=seq || rate!=input_rate)) reset();
    if (!expected) {
        tick=first_tick;
        rate=input_rate;
        if (rate!=sample_rate) {
            int error=0;
            src.reset(src_new(SRC_SINC_FASTEST,2,&error));
            if (!src) throw std::runtime_error(src_strerror(error));
        }
    }
    expected=seq+1u;
    while (!iq.empty()) {
        if (src && filled==block_size && !convert(false)) return false;
        const auto n=std::min(iq.size(),block_size-filled);
        if (src) {
            // Retain the last block until more input arrives or EOF flushes it.
            std::copy_n(iq.data(),n,input.data()+filled);
            filled+=n;
        } else {
            std::copy_n(iq.data(),n,filtered.data()+2*delay);
            if (!emit(n)) return false;
        }
        iq=iq.subspan(n);
    }
    return true;
}

void IqChannel::finish() {
    if (!expected) return;
    // Signal EOF with empty input. At high decimation libsamplerate can
    // otherwise return short when EOF coincides with a full input block.
    if (!src || (convert(false) && convert(true))) {
        std::fill_n(filtered.begin()+2*delay,delay,IQ{});
        emit(delay);
    }
    reset();
}

struct UsbDemod::State final : IqChannel {
    explicit State(Sink output) : IqChannel(std::move(output)) {}
    void detect(const IQ* samples,std::span<int16_t> output) override {
        static const auto taps=bandpass(100,3100);
        for (auto& pcm:output) {
            const float y=sideband(samples++,taps);
            pcm=static_cast<int16_t>(std::clamp(y*32768,-32768.0f,32767.0f));
        }
    }
};

UsbDemod::UsbDemod(Sink output) : state_(std::make_unique<State>(std::move(output))) {}
UsbDemod::~UsbDemod() = default;
void UsbDemod::reset() { state_->reset(); }
bool UsbDemod::push(uint32_t seq,double rate,int64_t tick,std::span<const IQ> iq) {
    return state_->push(seq,rate,tick,iq);
}
void UsbDemod::finish() { state_->finish(); }
} // namespace zdx
