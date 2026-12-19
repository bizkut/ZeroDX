#include "core/live_multi.hpp"
#include "core/multi_limits.hpp"
#include "core/net.hpp"
#include "core/rtl_tcp.hpp"
#include "core/rtl_usb.hpp"
#include "core/spy.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>

namespace zdx {
namespace {
constexpr int min_bandwidth = 40000;
constexpr int min_session = 250;
constexpr int64_t required_low = channels20.front().dial - 200;
constexpr int64_t required_high = channels20.back().dial + 3400;

bool rtl_source(Source source) {
    return source == Source::Usb || source == Source::RtlTcp;
}

bool verified_coverage(const Receiver& receiver) {
    if (!receiver.hf_verified || receiver.low > required_low || receiver.high < required_high)
        return false;
    if (rtl_source(receiver.source)) {
        const int64_t rate = receiver.rtl.rate;
        if (rate < split_rate || rate > std::numeric_limits<int>::max()) return false;
        for (const auto& channel : channels20)
            if (!multi_detail::covers_channel(static_cast<int>(rate), split_center, channel.dial))
                return false;
    } else if (receiver.source == Source::Spy) {
        // A directory limit must be known to be enough; a saved manual profile
        // without advertised bandwidth is negotiated at connection time.
        if ((receiver.public_directory || receiver.bandwidth > 0) &&
            receiver.bandwidth < min_bandwidth)
            return false;
    }
    return true;
}

bool public_capable(const Receiver& receiver) {
    if (!receiver.public_directory) return true;
    return receiver.idle && receiver.capacity==1 && receiver.can_control.value_or(false) &&
           receiver.bandwidth >= min_bandwidth;
}

bool eligible(const Receiver& receiver, const Request& request) {
    if (!receiver.available) return false;
    if (receiver.source != Source::Spy && !rtl_source(receiver.source)) return false;
    if (!request.locked.empty() && request.locked != receiver.id) return false;
    if (!request.region.empty() && request.region != receiver.region) return false;
    if (request.policy == Policy::LocalOnly && receiver.source != Source::Usb) return false;
    if (request.policy == Policy::RemoteOnly && receiver.source == Source::Usb) return false;
    if (receiver.session_seconds > 0 && receiver.session_seconds < min_session) return false;
    return public_capable(receiver) && verified_coverage(receiver);
}

void validate_run(const Receiver& receiver) {
    if (receiver.source != Source::Spy && !rtl_source(receiver.source))
        throw std::invalid_argument("Multi live needs SpyServer, RTL USB or rtl_tcp");
    if (!receiver.available) throw std::runtime_error("Receiver unavailable");
    if (receiver.public_directory) {
        if (!receiver.idle || receiver.capacity!=1) throw std::runtime_error("Need an idle single-client receiver");
        if (!receiver.can_control.value_or(false))
            throw std::runtime_error("Public receiver does not allow full control");
        if (receiver.bandwidth < min_bandwidth)
            throw std::runtime_error("Public receiver bandwidth below 40 kHz");
    }
    if (!verified_coverage(receiver)) throw std::runtime_error("Receiver does not cover the 20 m split");
}
} // namespace

std::vector<Receiver> multi_receivers(const Request& request, const std::vector<Receiver>& receivers) {
    std::vector<Receiver> out;
    out.reserve(receivers.size());
    for (const auto& receiver : receivers)
        if (eligible(receiver, request)) out.push_back(receiver);
    std::stable_sort(out.begin(), out.end(), [&](const Receiver& a, const Receiver& b) {
        if (request.policy == Policy::PreferLocal) {
            const bool local_a = a.source == Source::Usb, local_b = b.source == Source::Usb;
            if (local_a != local_b) return local_a;
        }
        if (a.favorite!=b.favorite) return a.favorite;
        if (a.public_directory!=b.public_directory) return !a.public_directory;
        const auto cost=[](const Receiver& r){ return rtl_source(r.source)?r.rtl.rate:uint32_t(split_rate); };
        return cost(a)<cost(b);
    });
    return out;
}

void run_multi(const Receiver& receiver, unsigned mask, LiveHooks hooks, std::stop_token stop) {
    validate_run(receiver);
    if (stop.stop_requested()) return;

    std::stop_source cancel;
    std::stop_callback relay(stop, [&] { cancel.request_stop(); });
    const auto token = cancel.get_token();

    std::mutex timer_mutex;
    std::condition_variable timer_cv;
    bool finished = false;
    std::atomic<bool> timed_out{false};
    std::thread timer;
    if (receiver.session_seconds > 0) {
        const auto limit = std::chrono::seconds(receiver.session_seconds);
        timer = std::thread([&,limit] {
            std::unique_lock lock(timer_mutex);
            if (!timer_cv.wait_for(lock, limit, [&] { return finished; })) {
                timed_out.store(true);
                cancel.request_stop();
            }
        });
    }

    std::exception_ptr failure;
    try {
        const auto now_ms = [] {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        };
        decode_stream(mask, std::move(hooks), token, [&](IqSink sink) {
            TcpStopScope tcp_stop(token, receiver.public_directory);
            const auto port = [&](int default_port) { return receiver.port ? receiver.port : default_port; };
            if (receiver.source == Source::Spy) {
                receive_spy(receiver.host, port(5555), split_center, std::move(sink), split_rate, receiver.public_directory);
                return;
            }
            auto rtl = receiver.rtl;
            const int64_t tuned = int64_t(split_center) + receiver.offset;
            if (tuned <= 0 || tuned > std::numeric_limits<uint32_t>::max())
                throw std::invalid_argument("RTL tuner frequency out of range");
            rtl.center_hz = static_cast<uint32_t>(tuned);
            if (receiver.source == Source::Usb) receive_usb(receiver.host, rtl, std::move(sink));
            else receive_rtl_tcp(receiver.host, port(1234), rtl, std::move(sink), 0);
        }, now_ms);
    } catch (...) {
        failure = std::current_exception();
    }
    {
        std::lock_guard lock(timer_mutex);
        finished = true;
    }
    timer_cv.notify_all();
    if (timer.joinable()) timer.join();

    if (timed_out.load() && !stop.stop_requested())
        throw std::runtime_error("Receiver session expired");
    if (failure && !cancel.stop_requested()) std::rethrow_exception(failure);
}
} // namespace zdx
