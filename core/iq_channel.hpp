#pragma once
#include "core/iq.hpp"
#include <array>
#include <samplerate.h>

namespace zdx::detail {
// Both listening and digital reception consume a continuous, delay-compensated
// 12 kHz channel. A discontinuity discards the tail; only EOF flushes it.
class IqChannel {
public:
    bool push(uint32_t seq,double input_rate,int64_t first_tick,std::span<const IQ> iq);
    void finish();
    void reset();
protected:
    explicit IqChannel(UsbDemod::Sink output,int shift_hz=0) : sink(std::move(output)),shift(shift_hz) {}
    ~IqChannel()=default;
    static constexpr int delay=120;
    using Taps=std::array<IQ,2*delay+1>;
    static Taps bandpass(double low,double high);
    static float sideband(const IQ* samples,const Taps& taps) {
        float y=0;
        for (size_t j=0;j<taps.size();++j)
            y+=samples[j].real()*taps[j].real()-samples[j].imag()*taps[j].imag();
        return y;
    }
private:
    virtual void detect(const IQ* samples,std::span<int16_t> output)=0;
    virtual void reset_detector() {}
    bool emit(size_t n);
    bool convert(bool final);
    void rotate(std::span<IQ> iq);
    static constexpr size_t block_size=4096;
    UsbDemod::Sink sink;
    std::optional<uint32_t> expected;
    uint32_t sequence=0;
    int64_t tick=0;
    double rate=0;
    // The dial lies shift Hz below the IQ center; the oscillator brings it to zero.
    const int shift;
    std::complex<double> oscillator{1,0},step{1,0};
    std::unique_ptr<SRC_STATE,decltype(&src_delete)> src{nullptr,src_delete};
    std::array<IQ,block_size> input;
    size_t filled=0;
    std::array<IQ,2*delay+block_size> filtered{};
    size_t discard=delay;
    std::array<int16_t,block_size> audio;
};
}
