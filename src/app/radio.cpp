#include "radio.hpp"
#include "core/session.hpp"
#include "core/scope/scope.hpp"
#include "core/recording.hpp"
#include "core/rtl_usb.hpp"
#include "core/wide/wide.hpp"
#include "core/hf/hfdl.hpp"
#include "src/model/model.hpp"
#include "src/platform/sound.hpp"
#include <atomic>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <utility>

namespace zdx {
using namespace std::chrono;
struct Radio::Impl {
    struct Job { Candidate pair; Reception mode; uint64_t generation; };
    std::mutex mutex;
    std::condition_variable_any ready;
    std::stop_source cancel;
    std::optional<Job> requested;
    uint64_t current = 0;
    uint64_t segment = 0;
    std::vector<RadioEvent> queue;
    Scope scope;
    ListeningBuffer buffer{60};
    bool playing = false;
    std::unique_ptr<Sound> sound;
    std::future<std::string> writer;
    std::atomic<bool> squelch{true};
    std::atomic<int> cw_tone{700};
    std::jthread worker{[this](std::stop_token stop) { run(stop); }};

    ~Impl() {
        worker.request_stop();
        { std::lock_guard guard(mutex); cancel.request_stop(); }
        ready.notify_one();
        worker.join();
    }

    void publish(RadioEvent event) {
        if (current != event.generation) return;
        if (queue.size() == 64) queue.erase(queue.begin());
        queue.push_back(std::move(event));
    }
    void run(std::stop_token shutdown) {
        // Retuning, scanning and naming stations reuse an open dongle; two idle
        // seconds release it to other applications.
        RtlKeepOpen dongle;
        const auto due = [&]{ return requested.has_value(); };
        std::unique_lock lock(mutex);
        for (;;) {
            if (!ready.wait_for(lock, shutdown, 2s, due)) {
                lock.unlock();
                dongle.close();
                lock.lock();
                if (!ready.wait(lock, shutdown, due)) return;
            }
            if (shutdown.stop_requested()) return;
            auto job = std::move(*requested);
            requested.reset();
            cancel = std::stop_source{};
            auto stop = cancel.get_token();
            const auto* digital = std::get_if<Mode>(&job.mode);
            // HFDL decodes IQ through dumphfdl; other data modes decode audio.
            const bool hfdl = digital && *digital == Mode::HFDL;
            const auto kind = digital && !weak_signal(*digital) && !hfdl ? std::optional(lab_kind(*digital)) : std::nullopt;
            lock.unlock();
            const auto id = job.generation;
            // Data modes: one Radio Lab decoder per continuous segment; a gap
            // finalizes it, so no partial message or picture is reported.
            std::unique_ptr<hf::Decoder> decoder;
            const int tone = !kind ? 0 : job.pair.data_tone ? job.pair.data_tone : hf::profile(*kind).tone;
            hf::Sink sink;
            sink.text = [&](int64_t tick, std::string_view text) {
                std::lock_guard guard(mutex);
                publish({RadioEvent::Decode, id, tick, {{std::string(text), float(tone), 0}}});
            };
            sink.report = [&](hf::Report report) {
                std::string text = report.text;
                if (report.position) {
                    char at[96];
                    std::snprintf(at, sizeof at, "  @ %.4f, %.4f %s", report.position->lat, report.position->lon,
                                  report.position->id.c_str());
                    text += at;
                }
                std::lock_guard guard(mutex);
                publish({RadioEvent::Decode, id, report.tick, {{std::move(text), 0, 0, std::move(report.fields)}}, {}, {}, {}, std::move(report)});
            };
            auto shown = steady_clock::time_point{};
            sink.image = [&](const hf::Image& image) {
                // A preview at most four times a second, and the last rows.
                const auto now = steady_clock::now();
                if (!image.complete && now - shown < 250ms) return;
                shown = now;
                auto preview = thumbnail(image);
                std::lock_guard guard(mutex);
                publish({RadioEvent::Image, id, image.start, {}, {}, {}, {}, {}, std::move(preview)});
            };
            sink.frame = [&](hf::Image&& image) {
                auto frame = std::make_shared<const hf::Image>(std::move(image));
                std::lock_guard guard(mutex);
                publish({RadioEvent::Frame, id, frame->start, {}, {}, {}, {}, {}, {}, std::move(frame)});
            };
            auto feed = [&](int64_t tick, std::span<const int16_t> pcm, bool first) {
                if (first || !decoder) {
                    if (decoder) decoder->finish();
                    decoder = hf::make({.kind = *kind, .tone = tone, .reverse = job.pair.data_reverse, .dial = job.pair.dial,
                                        .timed = true}, sink);
                }
                decoder->push(tick, pcm);
                return !stop.stop_requested();
            };
            // APRS reads the flat NFM tap; other data modes the session audio
            // (USB, or AM for ACARS).
            const DataTap tap = digital ? data_tap(*digital) : DataTap::None;
            const bool from_audio = kind && tap == DataTap::None;
            bool first_audio = true;
            int64_t last = 0;
            SessionHooks hooks;
            hooks.samples = [&](int64_t tick, std::span<const int16_t> pcm, bool first) {
                {
                    std::lock_guard guard(mutex);
                    if (id != current || stop.stop_requested()) return false;
                    if (first) { ++segment; scope.reset(); playing = false; }
                    buffer.push(tick, pcm, first);
                    scope.push(pcm);
                    if (first && !first_audio) publish({RadioEvent::Gap, id, tick});
                    if (first || tick - last >= sample_rate / 5) {
                        publish({RadioEvent::Audio, id, tick});
                        if (scope.signal()) publish({RadioEvent::Signal, id, tick});
                        last = tick;
                    }
                    first_audio = false;
                }
                // Decoders publish under the lock themselves.
                return !from_audio || feed(tick, pcm, first);
            };
            if (kind && !from_audio) hooks.data = feed;
            std::unique_ptr<hf::HfdlLive> link;
            std::optional<uint32_t> link_next;
            double link_rate = 0;
            if (hfdl) hooks.iq = [&](uint32_t seq, double rate, std::span<const IQ> iq) {
                // A gap or rate change restarts the helper on clean input.
                if (!link || link_next != seq || link_rate != rate) {
                    link.reset();
                    link = std::make_unique<hf::HfdlLive>(job.pair.dial, int(std::lround(rate)), sink);
                    link_rate = rate;
                }
                link_next = seq + 1;
                link->push(iq);
                return !stop.stop_requested();
            };
            hooks.decoded = [&](int64_t tick, const Messages& messages) {
                std::lock_guard guard(mutex);
                publish({RadioEvent::Decode, id, tick, messages});
            };
            hooks.status = [&](std::string_view text) {
                std::lock_guard guard(mutex);
                publish({RadioEvent::Status, id, 0, {}, {}, {}, std::string(text)});
            };
            hooks.cw_tone = &cw_tone;
            hooks.window = [&](uint32_t low, uint32_t high) {
                RadioEvent event{RadioEvent::Window, id};
                event.low = low;
                event.high = high;
                std::lock_guard guard(mutex);
                publish(std::move(event));
            };
            try {
                if (digital && vhf_data(*digital) && job.pair.receiver.source!=Source::Replay)
                    run_listen(job.pair.receiver,*data_tuning(*digital,job.pair.dial),std::move(hooks),stop,&squelch,tap);
                else if (digital)
                    run_session(job.pair,*digital,std::move(hooks),stop);
                else if (auto plan=std::get_if<ScanPlan>(&job.mode))
                    run_scan(job.pair.receiver,*plan,[&](std::span<const ScanLevel> levels) {
                        std::lock_guard guard(mutex);
                        if (id != current || stop.stop_requested()) return false;
                        publish({RadioEvent::Scan, id, 0, {}, {}, {levels.begin(), levels.end()}});
                        return true;
                    },stop);
                else if (job.pair.receiver.source==Source::Replay)
                    play_recording(job.pair.receiver.host,std::move(hooks),stop);
                else
                    run_listen(job.pair.receiver,std::get<Tuning>(job.mode),std::move(hooks),stop,&squelch);
                if (decoder) decoder->finish();
                link.reset();
                lock.lock();
                if (!stop.stop_requested()) publish({RadioEvent::End, id});
            } catch (const std::exception& ex) {
                // The helper's reader publishes under the mutex: join it first.
                link.reset();
                lock.lock();
                publish({RadioEvent::Error, id, 0, {}, ex.what()});
            }
        }
    }
};

Radio::Radio() : impl(std::make_unique<Impl>()) {}
Radio::~Radio() = default;
void Radio::change(uint64_t generation, const Candidate* pair, Reception mode) {
    std::lock_guard guard(impl->mutex);
    impl->cancel.request_stop();
    impl->current = generation;
    ++impl->segment;
    impl->requested.reset();
    impl->queue.clear();
    impl->scope.reset();
    impl->buffer.push(0, {}, true);
    impl->playing = false;
    if (pair) impl->requested.emplace(Impl::Job{*pair, mode, generation});
    impl->ready.notify_one();
}
std::vector<RadioEvent> Radio::events() {
    std::lock_guard guard(impl->mutex);
    return std::exchange(impl->queue, {});
}
SignalWindow Radio::window() {
    std::lock_guard guard(impl->mutex);
    return {impl->segment,impl->buffer.first_tick(),impl->buffer.history.snapshot()};
}
bool Radio::current_segment(uint64_t segment) {
    std::lock_guard guard(impl->mutex);
    return segment==impl->segment;
}
void Radio::render(Pixels& pixels, int cursor) {
    std::lock_guard guard(impl->mutex);
    impl->scope.render(pixels, impl->buffer.low_hz, impl->buffer.high_hz, cursor);
}
void Radio::audio(bool mute, int volume, int low, int high) {
    {
        std::lock_guard guard(impl->mutex);
        auto& b = impl->buffer;
        b.mute = mute;
        b.volume = volume;
        if (!mute && !impl->sound) b.live();
        if (b.low_hz != low || b.high_hz != high) b.filter(low, high);
    }
    if (!mute && !impl->sound) impl->sound = std::make_unique<Sound>([this](std::span<int16_t> out) {
        std::lock_guard guard(impl->mutex);
        auto& b = impl->buffer;
        if (!impl->playing && b.behind() < sample_rate / 8) std::fill(out.begin(), out.end(), 0);
        else impl->playing = b.play(out) == out.size();
    });
}
void Radio::squelch(bool on) { impl->squelch.store(on, std::memory_order_relaxed); }
void Radio::cw_pitch(int hz) { impl->cw_tone.store(hz, std::memory_order_relaxed); }
void Radio::seek(int seconds) {
    std::lock_guard guard(impl->mutex);
    if (seconds) impl->buffer.seek(seconds);
    else impl->buffer.live();
}
std::string Radio::save(const std::filesystem::path& directory, const Candidate& pair, Reception mode) {
    if (impl->writer.valid()) return "Saving in progress";
    std::lock_guard guard(impl->mutex);
    if (!impl->buffer.history.size()) return "Waiting for audio";
    auto stamp = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    const auto tuning=std::get_if<Tuning>(&mode);
    const auto name=tuning?label(tuning->demod):label(std::get<Mode>(mode));
    auto path = directory / (std::to_string(stamp) + "_" + name + ".wav");
    RecordingInfo info{pair.receiver.id,pair.dial,name,pair.receiver.source!=Source::Replay,tuning?tuning->cut:0};
    impl->writer = std::async(std::launch::async, [path, info, tick = impl->buffer.first_tick(),
                                                   audio = impl->buffer.history.snapshot()] {
        write_audio(path, info, tick, audio);
        return "Saved " + std::to_string(audio.size() / sample_rate) + "s to Files";
    });
    return "Saving WAV";
}
std::string Radio::saved() {
    if (impl->writer.valid() && impl->writer.wait_for(0ms) == std::future_status::ready) return impl->writer.get();
    return {};
}
} // namespace zdx
