#include "core/session.hpp"

#include "core/cw/cw.hpp"
#include "core/ftx/ftx.hpp"
#include "core/js8/js8.hpp"
#include "core/kiwi/kiwi.hpp"
#include "core/net.hpp"
#include "core/wave.hpp"
#include "core/rtl_tcp.hpp"
#include "core/rtl_usb.hpp"
#include "core/slots.hpp"
#include "core/spy.hpp"
#include "core/wspr/wspr.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace zdx {
namespace {
using namespace std::chrono;
using SampleTicks = duration<int64_t, std::ratio<1, sample_rate>>;

int64_t arrival_tick(size_t count, double rate) {
    if (!std::isfinite(rate) || rate < 8000) throw std::runtime_error("bad receiver sample rate");
    return duration_cast<SampleTicks>(system_clock::now().time_since_epoch()).count() -
           std::llround(count * double(sample_rate) / rate);
}

template<typename Sink>
void paced_wave(const std::filesystem::path& path,std::stop_token stop,Sink push) {
    Wave wave(path);
    const auto tick=wave.start.value_or(0);
    const auto start=steady_clock::now();
    std::mutex mutex;
    std::condition_variable_any pace;
    std::unique_lock lock(mutex);
    wave.blocks([&](auto seq,auto pcm,auto read) {
        const auto deadline=start+duration_cast<steady_clock::duration>(duration<double>(double(read)/wave.rate()));
        pace.wait_until(lock,stop,deadline,[]{return false;});
        return !stop.stop_requested() && push(seq,wave.rate(),tick,pcm,read==wave.frames());
    });
}

class Session {
public:
    Session(const Candidate& candidate, Mode mode, SessionHooks hooks)
        : candidate_(candidate), mode_(mode), hooks_(std::move(hooks)),
          slots_(mode, [this](Slot&& slot) { enqueue(std::move(slot)); },
                 [this](auto tick, auto pcm, bool first) { audio(tick, pcm, first); }) {}

    void run(std::stop_token stop) {
        std::stop_callback relay(stop, [this] { cancel_.request_stop(); });
        if (stopping()) return;
        std::thread decoder;
        if (slot_samples(mode_) && hooks_.decoded) decoder = std::thread([this] { decode(); });
        std::exception_ptr capture_error;
        try {
            if (candidate_.receiver.source == Source::Replay) {
                replay();
                std::lock_guard lock(mutex_);
                if (!stopping() && mode_ == Mode::CW) emit_cw(cw_end_, cw_.finish());
                eof_ = true;
            } else {
                live();
                cancel_.request_stop();
            }
        } catch (const TransportCancelled&) {
            cancel_.request_stop();
        } catch (...) {
            if (!stopping()) capture_error = std::current_exception();
            cancel_.request_stop();
        }
        ready_.notify_one();
        if (decoder.joinable()) decoder.join();
        if (decode_error_) std::rethrow_exception(decode_error_);
        if (capture_error) std::rethrow_exception(capture_error);
    }

private:
    const Candidate& candidate_;
    const Mode mode_;
    const SessionHooks hooks_;
    std::stop_source cancel_;
    std::mutex mutex_; // serializes hooks and gap invalidation, never held while decoding a slot
    std::condition_variable_any ready_;
    std::optional<Slot> pending_;
    uint64_t segment_ = 0;
    bool eof_ = false;
    std::exception_ptr decode_error_;
    std::optional<uint32_t> next_;
    double rate_ = 0;
    int cw_pitch_ = candidate_.cw_tone;
    CwDecoder cw_{candidate_.cw_tone, true}; // live listening hides E/T-only words
    int64_t cw_end_ = 0;
    Slots slots_;

    bool stopping() const { return cancel_.stop_requested(); }

    bool observe(uint32_t seq, double rate) {
        const bool gap = next_ && (*next_ != seq || rate != rate_);
        if (gap) {
            // In IQ mode this must precede demodulation: the new segment can
            // need several packets before it produces its first PCM block.
            std::lock_guard lock(mutex_);
            ++segment_;
            pending_.reset();
            slots_.reset();
            cw_.reset();
        }
        const bool first = !next_ || gap;
        next_ = seq + 1u;
        rate_ = rate;
        return first;
    }

    void emit_cw(int64_t tick, std::string text) {
        if (!text.empty() && hooks_.decoded && !stopping()) {
            Messages messages;
            messages.push_back({std::move(text), float(cw_pitch_), 0});
            hooks_.decoded(tick, messages);
        }
    }

    void audio(int64_t tick, std::span<const int16_t> pcm, bool first) {
        std::lock_guard lock(mutex_);
        if (stopping()) return;
        if (hooks_.samples && !hooks_.samples(tick, pcm, first)) {
            cancel_.request_stop();
            return;
        }
        if (mode_ == Mode::CW && hooks_.decoded && !stopping()) {
            // A new pitch starts a new decoder: the old one's partial letter
            // and learned speed belong to another signal.
            if (hooks_.cw_tone) {
                const int pitch = hooks_.cw_tone->load(std::memory_order_relaxed);
                if (pitch != cw_pitch_ && pitch > 0 && pitch < sample_rate / 2) {
                    cw_pitch_ = pitch;
                    cw_ = CwDecoder(pitch, true);
                }
            }
            cw_end_ = tick + static_cast<int64_t>(pcm.size());
            emit_cw(tick, cw_.push(pcm));
        }
    }

    void enqueue(Slot&& slot) {
        if (!hooks_.decoded || stopping()) return;
        {
            std::lock_guard lock(mutex_);
            pending_ = std::move(slot); // bounded to the latest waiting slot plus the active decode
        }
        ready_.notify_one();
    }

    void decode() {
        try {
            std::optional<Js8Decoder> js8;
            std::optional<uint64_t> previous_segment;
            std::unique_lock lock(mutex_);
            for (;;) {
                ready_.wait(lock, cancel_.get_token(), [this] { return pending_ || eof_; });
                if (stopping() || !pending_) return;
                auto slot = std::move(*pending_);
                pending_.reset();
                auto segment = segment_;
                lock.unlock();
                const auto utc = slot.start / sample_rate;
                if (is_js8(mode_) && previous_segment != segment) js8.emplace(mode_);
                previous_segment = segment;
                auto messages = is_js8(mode_) ? js8->decode(slot.samples, utc) :
                                mode_ == Mode::WSPR ? decode_wspr(slot.samples, utc, candidate_.dial) :
                                decode_ftx(mode_, slot.samples);
                lock.lock();
                if (!stopping() && segment == segment_) hooks_.decoded(slot.start, messages);
            }
        } catch (...) {
            decode_error_ = std::current_exception();
            cancel_.request_stop();
        }
    }

    bool push(uint32_t seq, double rate, int64_t tick, std::span<const int16_t> pcm, bool final = false) {
        if (stopping()) return false;
        slots_.push(seq, rate, tick, pcm, final);
        return !stopping();
    }

    void replay() {
        paced_wave(candidate_.receiver.host,cancel_.get_token(),[this](auto... args){return push(args...);});
    }

    void live() {
        const auto& receiver = candidate_.receiver;
        const auto& host = receiver.host;
        const auto port = [&](int default_port) { return receiver.port ? receiver.port : default_port; };
        const int dial = candidate_.dial;
        TcpStopScope tcp_stop(cancel_.get_token(), receiver.public_directory);
        const auto kiwi_config = [&] {
            const char* password = std::getenv("ZERODX_KIWI_PASSWORD");
            return KiwiConfig{host, port(8073), dial, password ? password : ""};
        };
        if (receiver.source == Source::Kiwi && !hooks_.iq) {
            receive_kiwi(kiwi_config(), [this](auto seq, auto rate, auto pcm) {
                return push(seq, rate, observe(seq, rate) ? arrival_tick(pcm.size(), rate) : 0, pcm);
            });
            return;
        }
        // HFDL takes IQ centered on the dial.
        const bool rtl_source = receiver.source == Source::Usb || receiver.source == Source::RtlTcp;
        const int shift = rtl_source && !hooks_.iq ? rtl_shift(receiver.rtl.rate) : 0;
        UsbDemod demod([this](auto seq, auto tick, auto pcm) { return push(seq, sample_rate, tick, pcm); }, shift);
        // A KiwiSDR's trusted GPS time of a packet replaces the arrival estimate.
        std::optional<std::pair<uint32_t, int64_t>> gps;
        auto iq_sink = [this, &demod, &gps](auto seq, auto rate, auto iq) {
            if (stopping()) return false;
            if (hooks_.iq && !hooks_.iq(seq, rate, iq)) return false;
            const auto tick = [&] {
                if (gps && gps->first == seq) return duration_cast<SampleTicks>(nanoseconds(gps->second)).count();
                return arrival_tick(iq.size(), rate);
            };
            return demod.push(seq, rate, observe(seq, rate) ? tick() : 0, iq);
        };
        if (receiver.source == Source::KiwiIQ || receiver.source == Source::Kiwi) {
            receive_kiwi_iq(kiwi_config(), iq_sink, [&gps](uint32_t seq, int64_t utc_ns) { gps.emplace(seq, utc_ns); });
        } else if (receiver.source == Source::Spy) {
            receive_spy(host, port(5555), dial, iq_sink, 12000, false, hooks_.window);
        } else {
            auto rtl = receiver.rtl;
            const auto tuned = int64_t(dial) + receiver.offset + shift;
            if (tuned <= 0 || tuned > std::numeric_limits<uint32_t>::max())
                throw std::invalid_argument("RTL tuner frequency out of range");
            rtl.center_hz = static_cast<uint32_t>(tuned);
            if (receiver.source == Source::Usb) receive_usb(host, rtl, iq_sink);
            else receive_rtl_tcp(host, port(1234), rtl, iq_sink, 0);
        }
    }
};
} // namespace

void play_recording(const std::filesystem::path& path,SessionHooks hooks,std::stop_token stop) {
    bool listening=true;
    Slots audio([&](int64_t tick,auto samples,bool first) {
        if (listening) listening=hooks.samples(tick,samples,first);
    });
    paced_wave(path,stop,[&](auto... args){audio.push(args...);return listening;});
}

void run_session(const Candidate& candidate, Mode mode, SessionHooks hooks, std::stop_token stop) {
    Session(candidate, mode, std::move(hooks)).run(stop);
}
} // namespace zdx
