#include "hf.hpp"
#include "core/hf/replay.hpp"
#include "core/multi.hpp"
#include "src/platform/voice_player.hpp"
#include <iomanip>
#include <algorithm>
#include <charconv>
#include <iostream>
#include <stdexcept>

namespace zdx {
int hf_command(int argc, char** argv) {
    using namespace hf;
    namespace fs = std::filesystem;
    if (argc < 2) throw std::invalid_argument(hf_usage);
    auto profile = std::ranges::find(profiles,std::string_view(argv[0]),&Profile::key);
    if (profile == profiles.end()) throw std::invalid_argument("Unknown replay mode");
    Input in{argv[1],{profile->kind}};
    fs::path directory;
    bool listen=false, selected=false;
    for (int i=2; i<argc; ++i) {
        const std::string_view option(argv[i]);
        if (option=="--reverse") { in.config.reverse=true; continue; }
        if (option=="--listen") {
            if (!profile->audible) throw std::invalid_argument("This mode has no audio playback");
            listen=true;
            continue;
        }
        if (option=="--us-tty") {
            if (profile->kind!=Kind::Rtty) throw std::invalid_argument("--us-tty requires RTTY");
            in.config.us_tty=true;
            continue;
        }
        if (++i==argc || !*argv[i]) throw std::invalid_argument("Missing option value");
        if (option=="--images") { directory=argv[i]; continue; }
        const std::string_view arg(argv[i]);
        if (option=="--channels") {
            if (profile->kind!=Kind::Multi || selected) throw std::invalid_argument("Use --channels once with multi");
            selected=true;
            in.channels=0;
            auto rest=arg;
            for (;;) {
                const auto comma=rest.find(',');
                const auto& channels=multi_bands[0].channels;
                auto it=std::ranges::find(channels,rest.substr(0,comma),&Channel::name);
                if (it==channels.end())
                    throw std::invalid_argument("Expected ft8, js8, ft4, wspr, js8slow, js8fast or js8turbo");
                const unsigned bit=1u<<(it-channels.begin());
                if (in.channels&bit) throw std::invalid_argument("Duplicate channel");
                in.channels|=bit;
                if (comma==rest.npos) break;
                rest.remove_prefix(comma+1);
            }
            continue;
        }
        if (option=="--stop-bits") {
            if (profile->kind!=Kind::Rtty || (arg!="1" && arg!="1.5")) throw std::invalid_argument("RTTY stop bits must be 1 or 1.5");
            in.config.short_stop = arg=="1";
            continue;
        }
        int64_t n;
        auto [p,ec] = std::from_chars(arg.data(),arg.data()+arg.size(),n);
        if (ec!=std::errc{} || p!=arg.data()+arg.size() || n<0) throw std::invalid_argument("Invalid number");
        if (option=="--start-ms" && n<=253402300799999LL) in.start_ms=n;
        else if (option=="--tone" && n>=100 && n<=5900) in.config.tone=int(n);
        else if (option=="--iq-rate" && n>=12000 && n<=3072000) in.iq_rate=int(n);
        else if (option=="--slot" && profile->kind==Kind::Dmr && (n==1 || n==2)) in.config.slot=int(n);
        else if (option=="--deemphasis" && profile->kind==Kind::Wfm && (n==50 || n==75)) in.config.deemphasis=int(n);
        else if (option=="--frequency-hz" && n>0 && n<=2000000000) in.config.dial=int(n);
        else throw std::invalid_argument("Invalid HF option or range: "+std::string(option));
    }
    const bool pictures = profile->kind == Kind::Sstv || profile->kind == Kind::Fax;
    if (!directory.empty() && !pictures) throw std::invalid_argument("--images requires sstv or fax");
    Metadata meta;
    int frames=0, complete=0;
    bool text = false;
    Sink sink;
    sink.text = [&](int64_t tick,std::string_view fragment) {
        if (in.config.kind == Kind::Beacon) std::cout << tick/12 << '\t' << fragment << '\n';
        else std::cout << fragment;
        text = true;
    };
    sink.status = [](std::string_view note) { std::cerr << note << '\n'; };
    sink.report = [&](Report report) {
        std::cout << report.tick/12 << '\t' << report.protocol << '\t' << report.text;
        if (const auto& fix=report.position)
            std::cout << "\tPOS " << fix->id << ' ' << std::fixed << std::setprecision(5) << fix->lat << ' ' << fix->lon;
        std::cout << '\n';
        text=true;
    };
    std::optional<VoicePlayer> player;
    if (listen) player.emplace();
    int64_t played=0;
    int peak=0;
    sink.audio = [&](std::span<const int16_t> pcm) {
        if (player) player->push(pcm,50);
        played+=pcm.size();
        for (auto value:pcm) peak=std::max(peak,std::abs(int(value)));
    };
    sink.frame = [&](Image&& image) {
        if (!image.rows) return;
        ++frames;
        if (image.complete) ++complete;
        const std::string status = image.complete ? "complete" : "partial";
        std::cout << image.start << '\t' << image.mode << '\t' << image.width << 'x' << image.rows << '\t' << status;
        if (!directory.empty()) {
            fs::create_directories(directory);
            auto name = std::to_string(image.start)+"_"+profile->key+"_"+status+".png";
            save_png(directory/name,image,meta);
            std::cout << '\t' << (directory/name).string();
        }
        std::cout << '\n';
    };
    replay(in,meta,std::move(sink));
    if (player) player->drain();
    if (!meta.hint.empty()) std::cerr << meta.hint << '\n';
    if (meta.split) {
        const auto& channels=multi_bands[0].channels;
        for (size_t i=0;i<channels.size();++i) {
            const auto& channel=meta.split->channel[i];
            if (channel.slots) std::cerr << label(channels[i].mode) << ": " << channel.slots << " slots, "
                << channel.messages << " messages, " << channel.pcm_samples << " samples\n";
        }
    }
    if (profile->audible) {
        std::cerr << "Audio: " << played << " samples at 12000 Hz; peak=" << peak << '\n';
        return played ? 0 : 2;
    }
    if (pictures && !frames) std::cerr << "No image synchronized\n";
    if (!pictures && !text && in.config.kind!=Kind::Beacon && profile->feed!=Feed::DataLink)
        std::cerr << "No complete result\n";
    // Exit 2 means valid input but no complete result, including partial images.
    return (pictures ? complete > 0 : text) ? 0 : 2;
}
}
