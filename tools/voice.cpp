#include "voice.hpp"
#include "core/dv/ambe.hpp"
#include "core/dv/dmr.hpp"
#include "core/dv/dstar.hpp"
#include "core/m17/receiver.hpp"

#include <sndfile.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace {
using namespace zdx;
using Wave = std::unique_ptr<SNDFILE, decltype(&sf_close)>;

class Speech {
public:
    Speech(const char* path, int channels) : path_(path), channels_(channels) {
        if (std::filesystem::exists(path)) throw std::runtime_error("output already exists");
    }
    void write(std::span<const int16_t> pcm) {
        if (!out_) {
            SF_INFO info{};
            info.samplerate = 8000;
            info.channels = channels_;
            info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16;
            out_.reset(sf_open(path_, SFM_WRITE, &info));
            if (!out_) throw std::runtime_error(sf_strerror(nullptr));
        }
        auto count = static_cast<sf_count_t>(pcm.size() / channels_);
        if (sf_writef_short(out_.get(), pcm.data(), count) != count)
            throw std::runtime_error(sf_strerror(out_.get()));
    }
    void finish(std::string_view label, size_t frames, int frame_ms) {
        if (!out_) throw std::runtime_error("no clear " + std::string(label) + " voice decoded");
        if (sf_close(out_.release())) throw std::runtime_error("cannot finish speech recording");
        std::cout << frames << " voice frames (" << frames * frame_ms << " ms)\n";
    }
private:
    const char* path_;
    int channels_;
    Wave out_{nullptr, sf_close};
};

template<class Receiver>
void play(SNDFILE* input, Receiver& receiver) {
    std::array<int16_t, 4096> buffer;
    while (auto n = sf_readf_short(input, buffer.data(), buffer.size()))
        receiver.push({buffer.data(), static_cast<size_t>(n)});
    if (sf_error(input)) throw std::runtime_error(sf_strerror(input));
}

// Interleave by capture time, not callback order: voice sync can occur on
// different bursts on each slot. Retain at most one superframe of overlap.
class DualSlot {
    Speech& speech_;
    std::array<int16_t, 2 * 2880> buffer_{};
    std::optional<uint64_t> start_;
public:
    explicit DualSlot(Speech& speech) : speech_(speech) {}
    void add(uint64_t tick, int channel, std::span<const int16_t> pcm) {
        const auto now = tick / 6; // 48 kHz to 8 kHz
        if (start_) {
            auto count = std::min<uint64_t>(now - *start_, buffer_.size() / 2);
            speech_.write(std::span(buffer_).first(count * 2));
            std::move(buffer_.begin() + 2 * count, buffer_.end(), buffer_.begin());
            std::fill(buffer_.end() - 2 * count, buffer_.end(), 0);
        }
        start_ = now;
        for (size_t i = 0; i < pcm.size(); ++i) buffer_[2 * i + channel] = pcm[i];
    }
    void finish() { if (start_) speech_.write(buffer_); }
};

void dmr(SNDFILE* input, Speech& speech, int slot) {
    DualSlot stereo(speech);
    std::array<std::optional<DmrCall>, 3> last;
    size_t frames = 0;
    DmrReceiver receiver([&](const DmrCall& call, uint64_t tick, std::span<const int16_t> pcm) {
        if (slot && call.slot != slot) return;
        if (last[call.slot] != call) {
            last[call.slot] = call;
            std::cout << "DMR " << (call.slot ? "BS TS" + std::to_string(call.slot) : "MS")
                      << " CC=" << call.color << " SRC=" << call.source
                      << (call.group ? " TG=" : " DST=") << call.destination << '\n';
        }
        if (slot) speech.write(pcm);
        else stereo.add(tick, call.slot == 2 ? 1 : 0, pcm);
        frames += pcm.size() / 160;
    });
    play(input, receiver);
    stereo.finish();
    speech.finish("DMR", frames, 20);
}

void dstar(SNDFILE* input, Speech& speech) {
    AmbeVoice voice;
    std::optional<DStarCall> previous;
    size_t frames = 0;
    DStarReceiver receiver([&](const DStarCall& call, const std::array<uint8_t, 9>& bytes) {
        if (!previous || previous->my != call.my || previous->your != call.your ||
            previous->rpt1 != call.rpt1 || previous->rpt2 != call.rpt2 || previous->text != call.text) {
            if (previous && previous->my != call.my) voice.reset();
            std::cout << "D-STAR MY=" << call.my << " YOUR=" << call.your << " RPT1=" << call.rpt1
                      << " RPT2=" << call.rpt2 << " TEXT=" << call.text << '\n';
            previous = call;
        }
        std::array<int16_t, 160> pcm;
        voice.dstar(bytes, pcm);
        speech.write(pcm);
        ++frames;
    });
    play(input, receiver);
    speech.finish("D-STAR", frames, 20);
}
} // namespace

void replay_voice(std::string_view mode, const char* input, const char* output, int slot) {
    SF_INFO info{};
    if (std::filesystem::path(input).extension() == ".dis") {
        info.channels = 1;
        info.samplerate = 48000;
        info.format = SF_FORMAT_RAW | SF_FORMAT_PCM_16 | SF_ENDIAN_LITTLE;
    }
    Wave in(sf_open(input, SFM_READ, &info), sf_close);
    if (!in) throw std::runtime_error(sf_strerror(nullptr));
    const int type = info.format & SF_FORMAT_TYPEMASK;
    if (info.channels != 1 || info.samplerate != 48000 ||
        (type != SF_FORMAT_WAV && type != SF_FORMAT_RAW) || (info.format & SF_FORMAT_SUBMASK) != SF_FORMAT_PCM_16)
        throw std::runtime_error("expected 48 kHz mono PCM16 discriminator WAV or raw .dis");
    Speech speech(output, mode == "dmr" && !slot ? 2 : 1);
    if (mode == "dmr") return dmr(in.get(), speech, slot);
    if (mode == "dstar") return dstar(in.get(), speech);
    size_t frames = 0;
    M17Receiver receiver([&](const M17Call& call, uint16_t number, std::span<const int16_t> pcm) {
        speech.write(pcm);
        if (!frames || number == 0)
            std::cout << "M17 " << call.source << " -> " << call.destination
                      << " CAN=" << call.can << " Codec2=" << call.bitrate << '\n';
        ++frames;
    });
    play(in.get(), receiver);
    speech.finish("M17", frames, 40);
}
