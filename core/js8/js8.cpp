#include "js8.hpp"

#include "DecodedText.h"
#include "Varicode.h"
#include "commons.h"
#include "gfsk8modem.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <stdexcept>
#include <vector>

namespace zdx {
namespace {

constexpr int kRingSamples = GFSK8_RX_SAMPLE_SIZE;

gfsk8::Submode submode(Mode mode) {
    switch (mode) {
    case Mode::JS8Slow: return gfsk8::Submode::Slow;
    case Mode::JS8Fast: return gfsk8::Submode::Fast;
    case Mode::JS8Turbo: return gfsk8::Submode::Turbo;
    default: return gfsk8::Submode::Normal;
    }
}
// The modem's decode mask has one bit per decoder in its own order
// (Normal, Fast, Turbo, Slow, Ultra), not the Varicode submode values.
int decode_mask(gfsk8::Submode speed) {
    switch (speed) {
    case gfsk8::Submode::Fast: return 1 << 1;
    case gfsk8::Submode::Turbo: return 1 << 2;
    case gfsk8::Submode::Slow: return 1 << 3;
    default: return 1 << 0;
    }
}

std::string trim_ascii(std::string text) {
    auto is_space = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    std::size_t first = 0;
    while (first < text.size() && is_space(static_cast<unsigned char>(text[first])))
        ++first;
    std::size_t last = text.size();
    while (last > first && is_space(static_cast<unsigned char>(text[last - 1])))
        --last;
    text.erase(last);
    text.erase(0, first);
    return text;
}

struct Pending {
    std::string text;
    int64_t last_utc = 0;
    float hz = 0.0f;
    float dt = 0.0f;
};

struct DecoderState {
    int period = 15;          // seconds
    float tolerance = 25.0f;  // Hz drift allowed between frames of one message
    gfsk8::Submode speed = gfsk8::Submode::Normal;
    int64_t previous = -1;
    std::unique_ptr<gfsk8::Decoder> decoder;
    std::vector<int16_t> ring;
    std::vector<Pending> pending;

    Pending *find_continuation(float hz, int64_t utc_seconds) {
        for (auto &p : pending) {
            if (p.last_utc + period == utc_seconds && std::abs(p.hz - hz) <= tolerance) {
                return &p;
            }
        }
        return nullptr;
    }
};

void append_frame(DecoderState &state, gfsk8::Decoded const &frame,
                  int64_t utc_seconds, Messages &out) {
    DecodedText parsed(frame.message, frame.frameType, frame.submode);
    std::string chunk = parsed.message();
    if (chunk.empty()) return;

    bool const is_first = (frame.frameType & Varicode::JS8CallFirst) != 0;
    bool const is_last = (frame.frameType & Varicode::JS8CallLast) != 0;

    if (is_first && is_last) {
        state.pending.erase(
            std::remove_if(state.pending.begin(), state.pending.end(),
                           [&](Pending const &p) {
                               return std::abs(p.hz - frame.frequencyHz) <= state.tolerance;
                           }),
            state.pending.end());
        auto text = trim_ascii(std::move(chunk));
        if (!text.empty()) out.push_back({std::move(text), frame.frequencyHz, frame.dtSeconds});
        return;
    }

    if (is_first) {
        state.pending.erase(
            std::remove_if(state.pending.begin(), state.pending.end(),
                           [&](Pending const &p) {
                               return std::abs(p.hz - frame.frequencyHz) <= state.tolerance;
                           }),
            state.pending.end());
        state.pending.push_back({std::move(chunk), utc_seconds, frame.frequencyHz, frame.dtSeconds});
        return;
    }

    if (Pending *continuation = state.find_continuation(frame.frequencyHz, utc_seconds)) {
        continuation->text += chunk;
        continuation->last_utc = utc_seconds;
        continuation->hz = frame.frequencyHz;
        continuation->dt = frame.dtSeconds;
        if (is_last) {
            auto text = trim_ascii(std::move(continuation->text));
            if (!text.empty()) out.push_back({std::move(text), frame.frequencyHz, frame.dtSeconds});
            auto it = std::find_if(state.pending.begin(), state.pending.end(),
                                   [&](Pending const &p) { return &p == continuation; });
            if (it != state.pending.end()) state.pending.erase(it);
        }
        return;
    }

    // A last-only fragment has no preceding data on this channel. It is not
    // a standalone message. Complete single-frame messages carry both flags.
    if (is_last) return;

    // A middle frame whose first frame was missed can still be completed by a
    // later frame carrying JS8CallLast.
    state.pending.push_back({std::move(chunk), utc_seconds, frame.frequencyHz, frame.dtSeconds});
}

} // namespace

struct Js8Decoder::State : DecoderState {};
Js8Decoder::Js8Decoder(Mode mode) : state_(std::make_unique<State>()) {
    if (!is_js8(mode)) throw std::invalid_argument("not a JS8 speed");
    state_->speed = submode(mode);
    state_->period = slot_samples(mode) / GFSK8_RX_SAMPLE_RATE;
    // Four tone spacings, as 25 Hz is for Normal's 6.25 Hz.
    state_->tolerance = float(4 * gfsk8::submodeParms(state_->speed).toneSpacingHz);
}
Js8Decoder::~Js8Decoder() = default;

Messages Js8Decoder::decode(std::span<const int16_t> pcm, int64_t utc_seconds) {
    Messages out;
    auto& state = *state_;
    const int slot = state.period * GFSK8_RX_SAMPLE_RATE;
    if (pcm.size() != static_cast<std::size_t>(slot)) return out;

    // The upstream modem copies input through a process-global scratch buffer.
    // Only serialize that modem; keep assembly and soft combining per session.
    static std::mutex modem;
    std::lock_guard lock(modem);
    if (!state.decoder) {
        state.decoder = std::make_unique<gfsk8::Decoder>(decode_mask(state.speed), 200, 4000);
        state.ring.assign(kRingSamples, 0);
    } else if (state.previous + state.period != utc_seconds) {
        state.decoder->reset();
        state.pending.clear();
    }
    state.previous = utc_seconds;
    std::erase_if(state.pending, [&](const Pending& p) {
        return p.last_utc + state.period != utc_seconds;
    });
    // Place the complete slot at the end of the modem's 60 s ring; the modem
    // aligns each speed's window to its period from the end-of-slot UTC.
    std::copy(pcm.begin(), pcm.end(), state.ring.end() - slot);
    const int end_of_slot = static_cast<int>((utc_seconds + state.period) % 86400);
    std::vector<gfsk8::Decoded> frames;
    state.decoder->decode(
        state.ring, end_of_slot,
        [&](gfsk8::Decoded const &frame) {
            if (frame.submode != static_cast<int>(state.speed)) return;
            auto same = std::find_if(frames.begin(), frames.end(),
                                     [&](gfsk8::Decoded const &seen) {
                                         return seen.frameType == frame.frameType &&
                                                seen.message == frame.message &&
                                                std::abs(seen.frequencyHz - frame.frequencyHz) < 2.0f;
                                     });
            if (same == frames.end()) frames.push_back(frame);
            else if (frame.snrDb > same->snrDb) *same = frame;
        });

    for (auto const &frame : frames)
        append_frame(state, frame, utc_seconds, out);

    return out;
}

} // namespace zdx
