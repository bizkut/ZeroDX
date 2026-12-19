#include "slots.hpp"

#include <samplerate.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace zdx {

Slots::Slots(Mode mode, Sink sink, Tap tap)
    : length_(slot_samples(mode)), sink_(std::move(sink)), tap_(std::move(tap)),
      converter_(nullptr, src_delete) {}
Slots::Slots(Tap tap) : length_(0), tap_(std::move(tap)), converter_(nullptr, src_delete) {}
Slots::~Slots() = default;

void Slots::reset() {
    next_.reset();
    slot_.samples.clear();
    converter_.reset();
}

void Slots::push(uint32_t seq, double rate, int64_t first_tick,
                 std::span<const int16_t> samples, bool final) {
    if (!std::isfinite(rate) || rate < 8000 || rate > 192000)
        throw std::invalid_argument("unsupported audio sample rate");
    if (next_ && (*next_ != seq || rate != rate_)) {
        ++gaps_;
        reset();
    }
    if (!next_) {
        rate_ = rate;
        tick_ = first_tick;
        first_ = true;
        skip_ = length_ ? static_cast<int>((length_ - first_tick % length_) % length_) : 0;
        slot_.start = first_tick + skip_;
        if (rate != sample_rate) {
            int err = 0;
            converter_.reset(src_new(SRC_SINC_FASTEST, 1, &err));
            if (!converter_) throw std::runtime_error(src_strerror(err));
        }
    }
    next_ = seq + 1u;
    if (!converter_) {
        append(samples);
        return;
    }

    // Preserve filter state across packet boundaries. Only flush on the final
    // replay block, never on a gap (the discarded tail belongs to the old stream).
    input_.resize(samples.size());
    src_short_to_float_array(samples.data(), input_.data(), static_cast<int>(samples.size()));
    std::array<float, 4096> output;
    std::array<int16_t, 4096> pcm;
    SRC_DATA data{};
    data.src_ratio = sample_rate / rate;
    data.data_in = input_.data();
    data.input_frames = static_cast<long>(input_.size());
    data.data_out = output.data();
    data.output_frames = output.size();
    data.end_of_input = final;
    do {
        if (int err = src_process(converter_.get(), &data))
            throw std::runtime_error(src_strerror(err));
        data.data_in += data.input_frames_used;
        data.input_frames -= data.input_frames_used;
        int n = static_cast<int>(data.output_frames_gen);
        src_float_to_short_array(output.data(), pcm.data(), n);
        append({pcm.data(), static_cast<size_t>(n)});
    } while (data.input_frames || (final && data.output_frames_gen == data.output_frames));
}

void Slots::append(std::span<const int16_t> pcm) {
    if (pcm.empty()) return;
    if (tap_) tap_(tick_, pcm, first_);
    tick_ += static_cast<int64_t>(pcm.size());
    first_ = false;
    if (!length_) return;
    const size_t skip = std::min<size_t>(skip_, pcm.size());
    skip_ -= static_cast<int>(skip);
    pcm = pcm.subspan(skip);
    while (!pcm.empty()) {
        auto& buf = slot_.samples;
        buf.reserve(length_);
        auto n = std::min(pcm.size(), length_ - buf.size());
        buf.insert(buf.end(), pcm.begin(), pcm.begin() + n);
        pcm = pcm.subspan(n);
        if (buf.size() == static_cast<size_t>(length_)) {
            int64_t next_start = slot_.start + length_;
            sink_(std::move(slot_));
            slot_ = Slot{next_start, {}};
        }
    }
}

} // namespace zdx
