#include "replay.hpp"
#include "hfdl.hpp"
#include "core/wide/wide.hpp"
#include "core/schedule.hpp"
#include "core/slots.hpp"
#include "core/wave.hpp"
#include <png.h>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace zdx::hf {
namespace {
class Voice final : public Decoder {
public:
    explicit Voice(Sink callbacks) : sink(std::move(callbacks)) {}
    void push(int64_t, std::span<const int16_t> pcm) override {
        if (sink.audio) sink.audio(pcm);
        count += pcm.size();
    }
    void finish() override {
        if (sink.status) sink.status("Voice only, no decoded report / " + std::to_string(count) + " samples");
    }
private:
    Sink sink;
    int64_t count = 0;
};
}

std::unique_ptr<Decoder> make(Config config, Sink sink) {
    if (config.reverse && !reversible(config.kind))
        throw std::invalid_argument("Polarity not supported for this mode");
    if (config.tone < 0 || config.tone > 5900 || (config.tone && config.tone < 100))
        throw std::invalid_argument("Audio center must be 100-5900 Hz");
    if (config.tone && !profiles.at(size_t(config.kind)).tone)
        throw std::invalid_argument("This mode has no adjustable audio tone");
    switch (config.kind) {
    case Kind::Rtty: case Kind::MarineRtty: return rtty(config,std::move(sink));
    case Kind::Navtex: case Kind::SitorB: return sitor(config,std::move(sink));
    case Kind::Dsc: return dsc(config,std::move(sink));
    case Kind::Selcal: return selcal(config,std::move(sink));
    case Kind::Volmet: return std::make_unique<Voice>(std::move(sink));
    case Kind::Aprs: return aprs(config,std::move(sink));
    case Kind::Acars: return acars(config,std::move(sink));
    case Kind::Ais: return ais(config,std::move(sink));
    case Kind::Rs41: return rs41(config,std::move(sink));
    case Kind::Pocsag: return pocsag(config,std::move(sink));
    case Kind::Flex: return flex(config,std::move(sink));
    case Kind::Dstar: case Kind::M17: case Kind::Dmr: return voice(config,std::move(sink));
    case Kind::Ysf: return ysf(config,std::move(sink));
    case Kind::Hfdl: case Kind::Vdl2: case Kind::Adsb: case Kind::Ism:
    case Kind::Am: case Kind::Nfm: case Kind::Wfm: case Kind::Multi:
        throw std::invalid_argument("This mode cannot use audio");
    case Kind::Psk31: case Kind::Psk63: case Kind::Psk125: return psk(config,std::move(sink));
    case Kind::Sstv: return sstv(config,std::move(sink));
    case Kind::Fax: return fax(config,std::move(sink));
    case Kind::Beacon: return beacon(config,std::move(sink));
    }
    throw std::invalid_argument("Unknown HF mode");
}

void replay(const Input& input, Metadata& meta, Sink sink, std::stop_token stop, std::function<void(int)> progress) {
    const auto kind=input.config.kind;
    const auto feed=profile(kind).feed;
    if (input.start_ms && (*input.start_ms<0 || *input.start_ms>253402300799999LL))
        throw std::invalid_argument("Invalid UTC start");
    if (input.config.slot<0 || input.config.slot>2 || (input.config.slot && kind!=Kind::Dmr))
        throw std::invalid_argument("Slot selection requires DMR TS1 or TS2");
    if (kind==Kind::Multi) {
        if (input.path.extension()!=".cu8" || !input.start_ms || input.config.reverse || input.config.tone)
            throw std::invalid_argument("20 m split needs CU8, rate, center and first-sample UTC ms");
        meta={input.path.filename().string(),input.config.dial,true,false,*input.start_ms*12,{}};
        const MultiInput capture{input.path,input.iq_rate,meta.dial,*input.start_ms,input.channels,0};
        auto stats=replay_channels(capture,[&](const Channel& channel,int64_t tick,const Messages& results) {
            if (!sink.report || results.empty()) return;
            for (const auto& msg:results) {
                char frequency[48];
                std::snprintf(frequency,sizeof frequency,"%d %.1f ",channel.dial,msg.hz);
                sink.report({tick,label(channel.mode),frequency+msg.text,{}});
            }
        },stop,std::move(progress));
        if (stop.stop_requested()) return;
        size_t count=0;
        for (const auto& channel:stats.channel) count+=channel.slots;
        char summary[96];
        std::snprintf(summary,sizeof summary,"%zu slots   /   %.1f%% peak budget   /   %.2f s IQ",
                      count,100*stats.worst_load,stats.seconds);
        meta.hint=summary;
        meta.split=stats;
        return;
    }
    if (feed==Feed::DataLink) return link_replay(input,meta,std::move(sink),stop,std::move(progress));
    if (feed==Feed::IQ) return iq_replay(input,meta,std::move(sink),stop,std::move(progress));
    if (input.iq_rate) throw std::invalid_argument("--iq-rate is for CU8 only");
    const bool flat=feed==Feed::Discriminator;
    Wave audio(input.path,flat);
    if (audio.frames() <= 0) throw std::invalid_argument("Empty WAV");
    auto config = input.config;
    config.timed = input.start_ms.has_value() || audio.start.has_value();
    if (!config.dial) config.dial = audio.capture.frequency;
    meta.source = audio.capture.source.empty() ? input.path.filename().string() : audio.capture.source;
    meta.timed = config.timed;
    meta.estimated = !input.start_ms && audio.capture.estimated;
    meta.start = input.start_ms ? *input.start_ms*12 : audio.start.value_or(0);
    meta.dial = config.dial;
    if (meta.dial) validate_rf(kind,meta.dial);
    // Frequency/schedule hints concern the recording start, never our current
    // clock. They do not satisfy a decoder or produce a position.
    meta.hint.clear();
    if (config.timed && config.dial &&
        (config.kind==Kind::Navtex || config.kind==Kind::MarineRtty || config.kind==Kind::Volmet)) {
        const auto tone = config.tone ? config.tone : profiles.at(size_t(config.kind)).tone;
        const int rf = config.dial + tone;
        const auto matches = Schedule({}).likely(rf,meta.start/sample_rate);
        for (const auto& match : matches) {
            if ((config.kind==Kind::Navtex && match.service=="NAVTEX") ||
                (config.kind==Kind::MarineRtty && match.service=="Marine RTTY") ||
                (config.kind==Kind::Volmet && match.service=="VOLMET")) {
                meta.hint="Likely: " + match.station + " (schedule only)";
                break;
            }
        }
    }
    auto decoder = make(config,std::move(sink));
    std::optional<Slots> normalizer;
    if (!flat) normalizer.emplace([&](int64_t tick, auto pcm, bool) { decoder->push(tick,pcm); });
    int last = -1;
    audio.blocks([&](auto seq, auto pcm, auto read) {
        if (stop.stop_requested()) return false;
        if (flat) decoder->push(meta.start*4 + read - int64_t(pcm.size()),pcm);
        else normalizer->push(seq,audio.rate(),meta.start,pcm,read == audio.frames());
        if (progress) {
            const int percent = int(100.0*read/audio.frames());
            if (percent != last) { progress(percent); last=percent; }
        }
        return true;
    });
    if (!stop.stop_requested()) decoder->finish();
}

void save_png(const std::filesystem::path& path, const Image& image, const Metadata& meta) {
    // Emit only recovered rows. A partial frame has its own status, not a
    // black padded region that could be mistaken for received pixels.
    if (image.rows <= 0 || image.width <= 0 || image.rgb.size() < size_t(image.width)*image.rows*3)
        throw std::invalid_argument("No recovered image");
    std::array<std::string,7> values{image.mode,meta.source,meta.dial ? std::to_string(meta.dial) : "unknown",
        image.complete ? "complete" : "partial",std::to_string(image.start),
        meta.timed ? (meta.estimated ? "estimated UTC" : "UTC") : "relative to WAV",
        std::to_string(image.height)};
    constexpr std::array keys{"Mode","Source","USB_Hz","Status","StartTick12000","Clock","RasterHeight"};
    std::array<png_text,keys.size()> tags{};
    for (size_t i=0; i<tags.size(); ++i) {
        tags[i].compression = PNG_ITXT_COMPRESSION_NONE;
        tags[i].key = const_cast<char*>(keys[i]);
        tags[i].text = values[i].data();
    }
    int fd = ::open(path.c_str(), O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
    if (fd < 0) throw std::system_error(errno,std::generic_category(),path.string());
    auto* file = fdopen(fd,"wb");
    auto* writer = file ? png_create_write_struct(PNG_LIBPNG_VER_STRING,nullptr,nullptr,nullptr) : nullptr;
    auto* info = writer ? png_create_info_struct(writer) : nullptr;
    bool ok = false;
    if (info && !setjmp(png_jmpbuf(writer))) {
        png_init_io(writer,file);
        png_set_IHDR(writer,info,image.width,image.rows,8,PNG_COLOR_TYPE_RGB,PNG_INTERLACE_NONE,
                     PNG_COMPRESSION_TYPE_DEFAULT,PNG_FILTER_TYPE_DEFAULT);
        png_set_text(writer,info,tags.data(),int(tags.size()));
        png_write_info(writer,info);
        for (int y=0; y<image.rows; ++y) png_write_row(writer,image.rgb.data()+size_t(y)*image.width*3);
        png_write_end(writer,info);
        ok = true;
    }
    if (writer) png_destroy_write_struct(&writer,&info);
    if (!file) close(fd);
    else if (std::fclose(file)) ok=false;
    if (!ok) {
        ::unlink(path.c_str());
        throw std::runtime_error("Cannot write HF image");
    }
}
}
