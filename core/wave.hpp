#pragma once
#include "core/recording.hpp"
#include <sndfile.h>
#include <charconv>

namespace zdx {
// Reader shared by the paced session, offline tools and lab. A missing UTC
// tag is different from a measured timestamp at the start of the epoch.
class Wave {
    SF_INFO info{};
    std::unique_ptr<SNDFILE, decltype(&sf_close)> file;
public:
    RecordingInfo capture{};
    std::optional<int64_t> start;
    explicit Wave(const std::filesystem::path& path, bool flat = false) : file(nullptr,sf_close) {
        const bool raw=flat && path.extension()==".dis";
        if (raw) {
            if (std::filesystem::file_size(path)%2) throw std::invalid_argument("Incomplete discriminator sample");
            info.channels=1;
            info.samplerate=48000;
            info.format=SF_FORMAT_RAW | SF_FORMAT_PCM_16 | SF_ENDIAN_LITTLE;
        }
        file.reset(sf_open(path.c_str(),SFM_READ,&info));
        if (!file) throw std::runtime_error(sf_strerror(nullptr));
        if (info.channels != 1 || (info.format & SF_FORMAT_TYPEMASK) != (raw ? SF_FORMAT_RAW : SF_FORMAT_WAV) ||
            (info.format & SF_FORMAT_SUBMASK) != SF_FORMAT_PCM_16)
            throw std::runtime_error("expected mono PCM16 WAV");
        if (flat && info.samplerate!=48000) throw std::invalid_argument("Need 48000 Hz flat discriminator audio");
        if (raw) return;
        const char* comment = sf_get_string(file.get(), SF_STR_COMMENT);
        if (!comment) return;
        std::string_view tag(comment);
        if (!tag.starts_with("ZeroDX UTC_ms=")) return;
        start = recording_start(tag);
        auto pos = tag.rfind(" RF_Hz=");
        const bool analog=pos!=tag.npos;
        if (!analog) pos=tag.rfind(" USB_Hz=");
        if (pos == tag.npos) return;
        auto dial = tag.substr(pos + (analog?7:8));
        auto end = dial.find(' ');
        const auto field = dial.substr(0,end);
        auto [p,err] = std::from_chars(field.data(),field.data()+field.size(),capture.frequency);
        if (err != std::errc{} || p != field.data()+field.size() || capture.frequency < 1 || capture.frequency > 2000000000)
            throw std::runtime_error("invalid recording frequency");
        if (end != dial.npos) capture.mode = dial.substr(end+1);
        if (analog) {
            const auto sep=capture.mode.find(" cut=");
            if (sep==std::string::npos) throw std::runtime_error("Missing audio bandwidth");
            auto cut=std::string_view(capture.mode).substr(sep+5);
            auto [last,error]=std::from_chars(cut.data(),cut.data()+cut.size(),capture.audio_cut);
            if (error!=std::errc{} || last!=cut.end() || capture.audio_cut<500 || capture.audio_cut>4000)
                throw std::runtime_error("Invalid audio bandwidth");
            capture.mode.resize(sep);
        }
        auto head = tag.substr(0,pos);
        auto origin = head.find(" estimated ");
        capture.estimated = origin != head.npos;
        if (!capture.estimated) origin = head.find(" replay ");
        if (origin != head.npos) capture.source = head.substr(origin + (capture.estimated ? 11 : 8));
    }
    int rate() const { return info.samplerate; }
    int64_t frames() const { return info.frames; }
    template<typename Callback> void blocks(Callback consume) {
        std::array<int16_t,1024> buffer;
        uint32_t seq = 0;
        for (sf_count_t read = 0; read < info.frames;) {
            const auto n = sf_readf_short(file.get(),buffer.data(),buffer.size());
            if (n <= 0) throw std::runtime_error("truncated input audio");
            read += n;
            if (!consume(seq++, std::span<const int16_t>(buffer.data(),size_t(n)), read)) break;
        }
    }
};
}
