#include "core/cw/cw.hpp"
#include "core/ftx/ftx.hpp"
#include "core/js8/js8.hpp"
#include "core/kiwi/kiwi.hpp"
#include "core/rtl_usb.hpp"
#include "core/rtl_tcp.hpp"
#include "core/slots.hpp"
#include "core/spy.hpp"
#include "core/wspr/wspr.hpp"
#include "monitor.hpp"
#include "voice.hpp"

#include "core/wave.hpp"
#include "hf.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace {
using namespace zdx;
namespace fs = std::filesystem;
using namespace std::chrono;

constexpr auto usage = R"(Usage:
  zerodx replay FILE.wav [--start-ms UTC_MS] [options]
  zerodx hf MODE FILE [HF Lab options below]
  zerodx iq FILE.cu8 --rate HZ [--start-ms UTC_MS] [options]
  zerodx devices
  zerodx kiwi|kiwi-iq HOST [--port 8073] [options]
  zerodx spy HOST [--port 5555] [options]
  zerodx rtl_tcp HOST [--port 1234] [RTL options] [options]
  zerodx rtl-usb INDEX|serial:ID [RTL options] [options]
  zerodx m17|dstar DISCRIMINATOR.wav SPEECH.wav
  zerodx dmr DISCRIMINATOR.wav SPEECH.wav [--slot both|1|2]

Modes: --mode ft8|ft4|js8|js8slow|js8fast|js8turbo|cw|wspr  --frequency-hz HZ  --tone HZ (CW, default 700)
Listening: --monitor (desktop spectrum, waterfall and audio) or --play (audio)
           --volume 0..100  --filter LOW:HIGH (Hz)  --scope FILE.png
Capture: --history SECONDS (default 60)  --export FILE.wav (recent unfiltered audio)
         --iq-seconds N --sigmf PREFIX (recent cu8 IQ; 64 MiB buffer maximum)
Live: --slots COUNT (default 1, CW counts 15 s blocks) --delay-ms MS --save DIR
RTL: --rate 240000 --ppm N --gain-tenths N --direct 0|1|2 --upconverter-hz HZ
Monitor keys: Space pause, Left/Right seek 5s, L live edge, M mute, +/- volume,
              Up/Down cursor, F narrow/wide, R export history, I export IQ, Esc quit.

Replay takes mono PCM16 WAV or unsigned interleaved I then Q centered on the dial.
First sample defaults to a slot boundary at epoch 0 unless stamped by ZeroDX.
--start-ms supplies Unix milliseconds. Partial digital slots are not decoded.
JS8 decodes one speed per run (Normal 15 s, Slow 30 s, Fast 10 s, Turbo 6 s).
WSPR requires full 120 s slots. CW is continuous, not slotted.
Use --save for full live slots, --export for pre-roll including partial audio.
Direct sampling selects I (1) or Q (2); default (0) uses the tuner with auto gain.
Use trusted networks. Network sources are plaintext. ZERODX_KIWI_PASSWORD optional.
Digital voice: flat 48 kHz mono PCM16 discriminator WAV or raw S16LE .dis input;
8 kHz speech WAV output. DMR stereo: TS1 left, TS2 right, MS left (clear LC only).
)";

struct Preset { std::string_view arg; Mode mode; const char* label; int dial; };
constexpr Preset presets[] = {
    {"ft8", Mode::FT8, "FT8", 14074000}, {"ft4", Mode::FT4, "FT4", 14080000},
    {"js8", Mode::JS8, "JS8", 14078000}, {"cw", Mode::CW, "CW", 14060000},
    {"wspr", Mode::WSPR, "WSPR", 14095600},
    {"js8slow", Mode::JS8Slow, "JS8 Slow", 14078000}, {"js8fast", Mode::JS8Fast, "JS8 Fast", 14078000},
    {"js8turbo", Mode::JS8Turbo, "JS8 Turbo", 14078000},
};

struct Options {
    std::string_view command;
    std::string source;
    int port;
    Preset preset = presets[0];
    RtlConfig rtl{0, 240000, 0, 0, {}};
    int upconverter = 0;
    int frequency = 0;
    int slots = 1;
    int tone = 700;
    int delay_ms = 0;
    std::optional<int64_t> start_ms;
    fs::path save;
    MonitorOptions monitor;
    bool live() const { return command != "replay" && command != "iq"; }
    RecordingInfo metadata() const {
        auto label = std::string(command);
        if (port) label += " " + source + ":" + std::to_string(port);
        return {label, frequency, preset.label, live()};
    }
};

int64_t number(std::string_view value, int64_t min, int64_t max) {
    int64_t n;
    auto end = value.data() + value.size();
    auto [p, ec] = std::from_chars(value.data(), end, n);
    if (ec != std::errc{} || p != end || n < min || n > max)
        throw std::invalid_argument("invalid number: " + std::string(value));
    return n;
}

Options parse(int argc, char** argv) {
    if (argc < 3) throw std::invalid_argument(usage);
    std::string_view cmd = argv[1];
    const bool rtl = cmd == "rtl-usb" || cmd == "rtl_tcp";
    const bool kiwi = cmd == "kiwi" || cmd == "kiwi-iq";
    Options opt{cmd, argv[2], cmd == "spy" ? 5555 : cmd == "rtl_tcp" ? 1234 : kiwi ? 8073 : 0};
    if ((opt.live() && !rtl && !opt.port) || opt.source.empty()) throw std::invalid_argument(usage);
    if (cmd == "iq") opt.rtl.rate = 0;
    auto& mon = opt.monitor;
    for (int i = 3; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--monitor") { mon.window = mon.play = true; continue; }
        if (arg == "--play") { mon.play = true; continue; }
        if (++i == argc || !*argv[i]) throw std::invalid_argument("missing value for " + std::string(arg));
        std::string_view value = argv[i];
        if (arg == "--mode") {
            auto it = std::ranges::find(presets, value, &Preset::arg);
            if (it == std::end(presets))
                throw std::invalid_argument("mode must be ft8, ft4, js8, js8slow, js8fast, js8turbo, cw or wspr");
            opt.preset = *it;
        } else if (arg == "--tone") opt.tone = number(value, 100, 3100);
        else if (arg == "--volume") mon.volume = number(value, 0, 100);
        else if (arg == "--filter") {
            auto colon = value.find(':');
            if (colon == value.npos) throw std::invalid_argument("filter must be LOW:HIGH in Hz");
            mon.low = number(value.substr(0, colon), 0, 3999);
            mon.high = number(value.substr(colon + 1), mon.low + 1, 4000);
        } else if (arg == "--history") mon.seconds = number(value, 1, 600);
        else if (arg == "--iq-seconds") mon.iq_seconds = number(value, 1, 600);
        else if (arg == "--scope") mon.png = value;
        else if (arg == "--export") mon.wav = value;
        else if (arg == "--sigmf") mon.sigmf = value;
        else if (!opt.live() && arg == "--start-ms") opt.start_ms = number(value, 0, 253402300799999LL);
        else if (opt.port && arg == "--port") opt.port = number(value, 1, 65535);
        else if (arg == "--frequency-hz") opt.frequency = number(value, 1, kiwi ? 30000000 : 2000000000);
        else if (opt.live() && arg == "--slots") opt.slots = number(value, 1, 10000);
        else if (opt.live() && arg == "--delay-ms") opt.delay_ms = number(value, 0, 10000);
        else if (opt.live() && arg == "--save") opt.save = value;
        else if ((rtl || cmd == "iq") && arg == "--rate") opt.rtl.rate = number(value, 10000, 3072000);
        else if (rtl && arg == "--ppm") opt.rtl.ppm = number(value, -1000, 1000);
        else if (rtl && arg == "--direct") opt.rtl.direct = number(value, 0, 2);
        else if (rtl && arg == "--gain-tenths") opt.rtl.gain_tenths = number(value, -100, 1000);
        else if (rtl && arg == "--upconverter-hz") opt.upconverter = number(value, 0, 1000000000);
        else throw std::invalid_argument("invalid option for " + std::string(cmd) + ": " + std::string(arg));
    }
    if (!opt.frequency) opt.frequency = opt.preset.dial;
    if (opt.preset.mode == Mode::CW) {
        mon.cursor = opt.tone;
        if (!opt.save.empty()) throw std::invalid_argument("CW is continuous; use --export FILE.wav instead of --save");
    }
    mon.directory = opt.save;
    if (!mon.sigmf.empty() && !mon.iq_seconds) throw std::invalid_argument("--sigmf requires --iq-seconds N");
    if (mon.iq_seconds && (cmd == "kiwi" || cmd == "replay" || (!mon.window && mon.sigmf.empty())))
        throw std::invalid_argument("IQ history requires an IQ input and --monitor or --sigmf");
    if (!opt.rtl.rate) throw std::invalid_argument("IQ replay requires --rate HZ");
    if (rtl) {
        if (opt.rtl.rate <= 225000 || (opt.rtl.rate > 300000 && opt.rtl.rate <= 900000))
            throw std::invalid_argument("unsupported RTL sample rate");
        if (opt.rtl.direct && (opt.rtl.gain_tenths || opt.upconverter))
            throw std::invalid_argument("direct sampling bypasses tuner gain and upconversion");
        opt.rtl.center_hz = uint32_t(opt.frequency) + opt.upconverter;
    }
    return opt;
}

class Session {
public:
    Session(const Options& opt, Monitor* monitor)
        : opt_(opt), monitor_(monitor), cw_(opt.tone),
          slots_(opt.preset.mode, [this](Slot&& s) { complete(std::move(s)); },
                 [this](auto tick, auto pcm, bool first) { audio(tick, pcm, first); }),
          demod_([this](auto seq, auto tick, auto pcm) { return push(seq, sample_rate, tick, pcm); }) {}

    void run() {
        if (!opt_.save.empty()) fs::create_directories(opt_.save);
        if (opt_.command == "replay") replay();
        else if (opt_.command == "iq") replay_iq();
        else live();
        if (job_.valid()) job_.get();
        if (opt_.preset.mode == Mode::CW) std::cout << cw_.finish() << '\n';
        else if (!count_ && !monitor_) throw std::runtime_error("no complete UTC slot in recording");
        else if (slots_.pending()) std::cerr << "ignored partial tail: " << slots_.pending() << " samples\n";
    }

private:
    const Options& opt_;
    Monitor* monitor_;
    CwDecoder cw_;
    std::optional<Js8Decoder> js8_;
    Slots slots_;
    UsbDemod demod_;
    int count_ = 0;
    int64_t cw_samples_ = 0;
    std::future<void> job_; // joined before any state it references is destroyed

    void audio(int64_t tick, std::span<const int16_t> pcm, bool first) {
        if (monitor_) monitor_->audio(tick, pcm, first);
        if (opt_.preset.mode != Mode::CW) return;
        if (first) cw_.reset();
        auto text = cw_.push(pcm);
        if (!text.empty()) std::cout << text << std::flush;
        cw_samples_ += pcm.size();
    }

    void decode(const Slot& slot) {
        auto start = steady_clock::now();
        auto mode = opt_.preset.mode;
        if (!opt_.save.empty()) {
            auto path = opt_.save / (std::to_string(slot.start / 12) + "_" + opt_.preset.label + ".wav");
            write_audio(path, opt_.metadata(), slot.start, slot.samples);
        }
        const auto utc = slot.start / sample_rate;
        if (is_js8(mode) && !js8_) js8_.emplace(mode);
        auto lines = is_js8(mode) ? js8_->decode(slot.samples, utc) :
                     mode == Mode::WSPR ? decode_wspr(slot.samples, utc, opt_.frequency) : decode_ftx(mode, slot.samples);
        for (const auto& line : lines)
            std::cout << slot.start / 12 << '\t' << opt_.preset.label << '\t' << std::fixed << std::setprecision(1)
                      << line.hz << '\t' << std::setprecision(3) << line.dt << '\t' << line.text << '\n';
        std::cout.flush();
        std::cerr << opt_.preset.label << " slot_ms=" << slot.start / 12 << " messages=" << lines.size()
                  << " decode_ms=" << duration_cast<milliseconds>(steady_clock::now() - start).count() << '\n';
    }

    void complete(Slot&& slot) {
        ++count_;
        if (!opt_.live() && !opt_.monitor.play) return decode(slot);
        if (job_.valid()) {
            if (job_.wait_for(seconds(0)) != std::future_status::ready)
                throw std::runtime_error("decoder exceeded slot deadline");
            job_.get();
        }
        job_ = std::async(std::launch::async, [this, s = std::move(slot)] { decode(s); });
    }

    bool push(uint32_t seq, double rate, int64_t tick, std::span<const int16_t> pcm, bool final = false) {
        int gaps = slots_.gaps();
        slots_.push(seq, rate, tick, pcm, final);
        if (slots_.gaps() != gaps) std::cerr << "stream discontinuity: resynchronizing\n";
        if (!opt_.live()) return true;
        if (opt_.preset.mode == Mode::CW) return cw_samples_ < int64_t(opt_.slots) * 15 * sample_rate;
        return count_ < opt_.slots;
    }

    bool iq(uint32_t seq, double rate, int64_t tick, std::span<const IQ> samples) {
        if (monitor_) monitor_->iq(seq, rate, tick, samples);
        return demod_.push(seq, rate, tick, samples);
    }

    void replay() {
        Wave wave(opt_.source);
        auto tick = opt_.start_ms ? *opt_.start_ms * 12 : wave.start.value_or(0);
        wave.blocks([&](auto seq, auto pcm, auto read) {
            return push(seq, wave.rate(), tick, pcm, read == wave.frames());
        });
    }

    void replay_iq() {
        std::ifstream input(opt_.source, std::ios::binary);
        if (!input) throw std::runtime_error("cannot open IQ recording: " + opt_.source);
        RtlBytes bytes([&](auto seq, auto rate, auto samples) {
            return iq(seq, rate, opt_.start_ms.value_or(0) * 12, samples);
        });
        std::array<uint8_t, 16384> block;
        while (input.read(reinterpret_cast<char*>(block.data()), block.size()) || input.gcount())
            bytes.push({block.data(), static_cast<size_t>(input.gcount())}, opt_.rtl.rate);
        if (!input.eof()) throw std::runtime_error("IQ recording read failure");
        bytes.finish();
        demod_.finish();
    }

    void live() {
        const char* password = std::getenv("ZERODX_KIWI_PASSWORD");
        KiwiConfig cfg{opt_.source, opt_.port, opt_.frequency, password ? password : ""};
        std::cerr << opt_.command << " USB " << opt_.frequency << " Hz; UTC "
                  << (opt_.command == "kiwi-iq" ? "from GPS stamps when trusted, else " : "")
                  << "estimated from arrival, delay_ms=" << opt_.delay_ms
                  << (opt_.command == "kiwi-iq" ? " (arrival only)" : "") << '\n';
        const auto period = std::max(15, slot_samples(opt_.preset.mode) / sample_rate);
        auto deadline = steady_clock::now() + seconds(60 + (opt_.slots + 1) * period);
        auto timestamp = [&](size_t n, double rate) {
            if (steady_clock::now() >= deadline) throw std::runtime_error("capture deadline exceeded");
            auto now = duration_cast<duration<int64_t, std::ratio<1, sample_rate>>>(system_clock::now().time_since_epoch());
            if (!std::isfinite(rate) || rate < 8000) throw std::runtime_error("bad receiver sample rate");
            return now.count() - opt_.delay_ms * 12 - std::llround(n * double(sample_rate) / rate);
        };
        // kiwi-iq: a packet's trusted GPS time replaces the estimate (and --delay-ms).
        std::optional<std::pair<uint32_t, int64_t>> gps;
        bool told = false;
        if (opt_.command == "kiwi") {
            receive_kiwi(cfg, [&](auto seq, auto rate, auto pcm) {
                return push(seq, rate, timestamp(pcm.size(), rate), pcm);
            });
        } else {
            auto sink = [&](auto seq, auto rate, auto samples) {
                auto tick = timestamp(samples.size(), rate);
                const bool anchor = !told; // the first packet anchors the slots
                told = true;
                if (gps && gps->first == seq) {
                    const auto first = duration_cast<duration<int64_t, std::ratio<1, sample_rate>>>(nanoseconds(gps->second));
                    if (anchor) {
                        const auto end = nanoseconds(gps->second) + nanoseconds(std::llround(samples.size() * 1e9 / rate));
                        std::cerr << "UTC from KiwiSDR GPS; packet arrived "
                                  << duration_cast<milliseconds>(system_clock::now().time_since_epoch() - end).count()
                                  << " ms after its last sample\n";
                    }
                    tick = first.count();
                }
                return iq(seq, rate, tick, samples);
            };
            if (opt_.command == "kiwi-iq")
                receive_kiwi_iq(cfg, sink, [&](uint32_t seq, int64_t utc_ns) { gps.emplace(seq, utc_ns); });
            else if (opt_.command == "spy")
                receive_spy(opt_.source, opt_.port, opt_.frequency, sink, 12000, false, [](uint32_t low, uint32_t high) {
                    std::cerr << "SpyServer tuning window " << low << "-" << high << " Hz\n";
                });
            else if (opt_.command == "rtl_tcp") receive_rtl_tcp(opt_.source, opt_.port, opt_.rtl, sink);
            else receive_usb(opt_.source, opt_.rtl, sink);
        }
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage << "\nHF Lab: zerodx hf " << hf_usage << '\n';
        return 0;
    }
    try {
        const std::string_view command = argc > 1 ? argv[1] : "";
        if (command == "hf") return hf_command(argc-2,argv+2);
        if (command == "m17" || command == "dstar" || command == "dmr") {
            int slot = 0;
            if (command == "dmr" && argc == 6 && std::string_view(argv[4]) == "--slot") {
                if (std::string_view(argv[5]) != "both") slot = number(argv[5], 1, 2);
            } else if (argc != 4) throw std::invalid_argument(usage);
            replay_voice(command, argv[2], argv[3], slot);
            return 0;
        }
        if (argc == 2 && command == "devices") {
            auto devices = rtl_devices();
            if (devices.empty()) std::cerr << "No RTL-SDR USB dongles found\n";
            for (const auto& device : devices) std::cout << device << '\n';
            return 0;
        }
        auto opt = parse(argc, argv);
        if (opt.monitor.enabled()) {
            Monitor monitor(opt.monitor, opt.metadata(), opt.live());
            monitor.run([&] { Session(opt, &monitor).run(); });
        } else Session(opt, nullptr).run();
    } catch (const std::exception& err) {
        std::cerr << "zerodx: " << err.what() << '\n';
        return 1;
    }
}
