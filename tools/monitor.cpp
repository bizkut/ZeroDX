#include "monitor.hpp"
#include "core/scope/scope.hpp"

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <png.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace zdx {
namespace {
using namespace std::chrono;
using Pixels = std::array<uint32_t, 320 * 170>;
struct Stop {};

void save_png(const Pixels& pixels, const std::filesystem::path& path) {
    if (std::filesystem::exists(path)) throw std::runtime_error("scope image already exists");
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    img.width = 320;
    img.height = 170;
    img.format = PNG_FORMAT_BGRA;
    if (!png_image_write_to_file(&img, path.c_str(), 0, pixels.data(), 0, nullptr))
        throw std::runtime_error(img.message);
}

void check(bool ok) {
    if (!ok) throw std::runtime_error(std::string("SDL: ") + SDL_GetError());
}
} // namespace

// Media preview for the headless CLI. No application widget or screen state
// lives here: the same Scope pixel buffer is usable by the LVGL front end.
struct Monitor::State {
    MonitorOptions opts;
    RecordingInfo info;
    bool live;
    std::mutex lock;
    ListeningBuffer buffer;
    std::unique_ptr<Scope> scope;
    std::optional<IqHistory> iq;
    std::mutex iq_lock;
    std::future<void> writer;
    std::atomic<bool> stop = false;
    bool started = false, ended = false;
    uint64_t underruns = 0, received = 0;
    steady_clock::time_point epoch;
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;
    SDL_AudioDeviceID device = 0;
    uint32_t subsystems = 0;
    int cursor;

    State(const MonitorOptions& options, RecordingInfo metadata, bool realtime)
        : opts(options), info(std::move(metadata)), live(realtime), buffer(opts.seconds), cursor(opts.cursor) {
        buffer.volume = opts.volume;
        buffer.filter(opts.low, opts.high);
        if (opts.window || !opts.png.empty()) scope = std::make_unique<Scope>();
        if (opts.iq_seconds) iq.emplace(opts.iq_seconds);
    }
    ~State() {
        if (device) SDL_CloseAudioDevice(device);
        if (texture) SDL_DestroyTexture(texture);
        if (renderer) SDL_DestroyRenderer(renderer);
        if (window) SDL_DestroyWindow(window);
        if (subsystems) SDL_QuitSubSystem(subsystems);
    }

    static void playback(void* context, Uint8* data, int len) {
        auto& s = *static_cast<State*>(context);
        std::span<int16_t> dest(reinterpret_cast<int16_t*>(data), size_t(len) / sizeof(int16_t));
        std::lock_guard guard(s.lock);
        if (!s.started && s.buffer.behind() < sample_rate / 8 && !s.ended) {
            std::fill(dest.begin(), dest.end(), 0);
            return;
        }
        s.started = true;
        if (s.buffer.play(dest) < dest.size() && !s.buffer.paused && !s.ended) {
            ++s.underruns;
            s.started = false;
        }
    }

    void open() {
        if (!opts.play && !opts.window) return;
        SDL_SetMainReady();
        subsystems = (opts.window ? SDL_INIT_VIDEO : 0) | (opts.play ? SDL_INIT_AUDIO : 0);
        check(SDL_InitSubSystem(subsystems) == 0);
        if (opts.window) {
            window = SDL_CreateWindow("ZeroDX", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                      960, 510, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
            check(window);
            renderer = SDL_CreateRenderer(window, -1, 0);
            check(renderer);
            check(SDL_RenderSetLogicalSize(renderer, 320, 170) == 0);
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 320, 170);
            check(texture);
            std::cerr << "Space pause | Left/Right 5s | L live | M mute | +/- volume | Up/Down cursor | "
                         "F narrow/wide | R save WAV | I save IQ | Esc quit\n";
        }
        if (opts.play) {
            SDL_AudioSpec spec{};
            spec.freq = sample_rate;
            spec.channels = 1;
            spec.format = AUDIO_S16SYS;
            spec.samples = 512;
            spec.userdata = this;
            spec.callback = playback;
            device = SDL_OpenAudioDevice(nullptr, 0, &spec, nullptr, 0);
            check(device != 0);
            SDL_PauseAudioDevice(device, 0);
        }
    }

    void dump(bool raw) {
        if (writer.valid()) {
            if (writer.wait_for(0ms) != std::future_status::ready) {
                std::cerr << "export still running\n";
                return;
            }
            writer.get();
        }
        auto stamp = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        auto path = opts.directory / (std::to_string(stamp) + "_" + info.mode);
        if (raw) {
            if (!iq) { std::cerr << "enable IQ history with --iq-seconds N\n"; return; }
            std::lock_guard guard(iq_lock);
            if (!have_iq) return;
            writer = std::async(std::launch::async, [shot = iq->snapshot(), path, meta = info] {
                shot.save(path, meta);
                std::cerr << "Saved " << path << ".sigmf-data and metadata\n";
            });
        } else {
            std::lock_guard guard(lock);
            if (!buffer.history.size()) return;
            path += ".wav";
            writer = std::async(std::launch::async, [pcm = buffer.history.snapshot(), tick = buffer.first_tick(), path, meta = info] {
                write_audio(path, meta, tick, pcm);
                std::cerr << "Saved " << path << '\n';
            });
        }
    }
    bool have_iq = false;
    bool narrow = false;
    void key(SDL_Keycode key) {
        if (key == SDLK_r || key == SDLK_i) { dump(key == SDLK_i); return; }
        std::lock_guard guard(lock);
        switch (key) {
        case SDLK_ESCAPE: stop = true; return;
        case SDLK_SPACE: buffer.paused = !buffer.paused; return;
        case SDLK_LEFT: buffer.seek(-5); return;
        case SDLK_RIGHT: buffer.seek(5); return;
        case SDLK_l: buffer.live(); return;
        case SDLK_m: buffer.mute = !buffer.mute; return;
        case SDLK_PLUS: case SDLK_EQUALS: buffer.volume = std::min(100, buffer.volume + 5); return;
        case SDLK_MINUS: buffer.volume = std::max(0, buffer.volume - 5); return;
        case SDLK_UP: cursor = std::min(4000, cursor + 50); break;
        case SDLK_DOWN: cursor = std::max(0, cursor - 50); break;
        case SDLK_f: narrow = !narrow; break;
        default: return;
        }
        if (narrow) buffer.filter(std::max(0, cursor - 200), std::min(4000, cursor + 200));
        else buffer.filter(opts.low, opts.high);
    }

    void display(Pixels& pixels) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) stop = true;
            if (event.type == SDL_KEYDOWN) key(event.key.keysym.sym);
        }
        std::string title = "ZeroDX  |  " + info.mode + "  " + std::to_string(info.frequency) + " Hz  |  ";
        {
            std::lock_guard guard(lock);
            scope->render(pixels, buffer.low_hz, buffer.high_hz, cursor);
            title += live ? "LIVE" : "FILE";
            if (buffer.paused) title += "  PAUSED";
            if (buffer.behind() > sample_rate / 2) title += "  -" + std::to_string(buffer.behind() / sample_rate) + "s";
            title += "  |  " + std::to_string(buffer.low_hz) + "–" + std::to_string(buffer.high_hz) + " Hz";
            title += buffer.mute ? "  MUTE" : "  " + std::to_string(buffer.volume) + "%";
        }
        SDL_SetWindowTitle(window, title.c_str());
        check(SDL_UpdateTexture(texture, nullptr, pixels.data(), 320 * sizeof(uint32_t)) == 0);
        check(SDL_RenderClear(renderer) == 0);
        check(SDL_RenderCopy(renderer, texture, nullptr, nullptr) == 0);
        SDL_RenderPresent(renderer);
    }

    void finish(Pixels& pixels) {
        if (device) SDL_PauseAudioDevice(device, 1);
        if (writer.valid()) writer.get();
        if (!opts.png.empty()) {
            scope->render(pixels, buffer.low_hz, buffer.high_hz, cursor);
            save_png(pixels, opts.png);
        }
        if (!opts.wav.empty()) write_audio(opts.wav, info, buffer.first_tick(), buffer.history.snapshot());
        if (!opts.sigmf.empty()) iq->snapshot().save(opts.sigmf, info);
        if (device) std::cerr << "audio underruns=" << underruns << " history overruns=" << buffer.overruns << '\n';
    }
};

Monitor::Monitor(const MonitorOptions& options, RecordingInfo info, bool live)
    : state_(std::make_unique<State>(options, std::move(info), live)) {}
Monitor::~Monitor() = default;

void Monitor::audio(int64_t tick, std::span<const int16_t> pcm, bool first) {
    auto& s = *state_;
    if (s.stop) throw Stop{};
    if (!s.live && (s.opts.window || s.opts.play)) {
        if (!s.received) s.epoch = steady_clock::now();
        const auto due = s.epoch + microseconds(s.received * 1000000 / sample_rate);
        if (due > steady_clock::now()) std::this_thread::sleep_until(due);
        s.received += pcm.size();
    }
    std::lock_guard guard(s.lock);
    if (first) {
        s.started = false;
        if (s.scope) s.scope->reset();
    }
    if (s.opts.play || s.opts.window || !s.opts.wav.empty()) s.buffer.push(tick, pcm, first);
    if (s.scope) s.scope->push(pcm);
}

void Monitor::iq(uint32_t seq, double rate, int64_t tick, std::span<const IQ> samples) {
    auto& s = *state_;
    if (!s.iq) return;
    std::lock_guard guard(s.iq_lock);
    s.iq->push(seq, rate, tick, samples);
    s.have_iq = true;
}

void Monitor::run(const std::function<void()>& receive) {
    auto& s = *state_;
    s.open();
    Pixels pixels;
    if (!s.opts.window && !s.opts.play) {
        receive();
    } else {
        auto worker = std::async(std::launch::async, [&] {
            try { receive(); } catch (const Stop&) {}
        });
        try {
            while (worker.wait_for(33ms) != std::future_status::ready) {
                if (s.window) s.display(pixels);
            }
            worker.get();
            if (s.device) {
                for (;;) {
                    {
                        std::lock_guard guard(s.lock);
                        s.ended = true;
                        if (!s.buffer.behind() || s.stop) break;
                    }
                    if (s.window) s.display(pixels);
                    std::this_thread::sleep_for(33ms);
                }
                if (!s.stop) std::this_thread::sleep_for(90ms);
            }
        } catch (...) {
            s.stop = true;
            throw;
        }
    }
    s.finish(pixels);
}
} // namespace zdx
