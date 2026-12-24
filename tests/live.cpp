#include "core/search.hpp"
#include "core/session.hpp"

#include <sndfile.h>

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace zdx;
using namespace std::chrono;
constexpr int rate = 240000;
constexpr size_t bytes_per_tick = 2 * (rate / sample_rate);
constexpr size_t slot = slot_samples(Mode::FT4);
constexpr size_t prefix = 1024 * bytes_per_tick + 1;
constexpr int dial = 14'080'000;
constexpr int retuned_dial = 7'047'500;
constexpr int offset = 125'000'000;
constexpr int64_t utc = 1'700'000'000;
constexpr Search::Time now{};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Socket {
    int fd;
    explicit Socket(int descriptor = ::socket(AF_INET, SOCK_STREAM, 0)) : fd(descriptor) {
        require(fd >= 0, "could not open loopback socket");
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { ::close(fd); }

    bool readable(int ms) const {
        pollfd event{fd, POLLIN, 0};
        const int result = ::poll(&event, 1, ms);
        require(result >= 0, "loopback poll failed");
        return result > 0;
    }

    void send(std::span<const uint8_t> data) const {
        while (!data.empty()) {
            const auto n = ::send(fd, data.data(), data.size(), 0);
            if (n < 0 && errno == EINTR) continue;
            require(n > 0, "loopback send failed");
            data = data.subspan(static_cast<size_t>(n));
        }
    }

    void read(std::span<uint8_t> data) const {
        while (!data.empty()) {
            require(readable(2000), "peer did not send tuning commands");
            const auto n = ::recv(fd, data.data(), data.size(), 0);
            require(n > 0, "peer closed before tuning");
            data = data.subspan(static_cast<size_t>(n));
        }
    }

    void expect_closed() const {
        uint8_t byte;
        require(readable(1000) && ::recv(fd, &byte, 1, 0) == 0, "session did not release its TCP socket");
    }
};

struct Listener {
    Socket socket;
    int port;
    Listener() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof(address);
        require(::bind(socket.fd, reinterpret_cast<const sockaddr*>(&address), size) == 0 &&
                ::listen(socket.fd, 2) == 0 &&
                ::getsockname(socket.fd, reinterpret_cast<sockaddr*>(&address), &size) == 0,
                "could not bind localhost listener");
        port = ntohs(address.sin_port);
    }

    Socket accept() const {
        require(socket.readable(2000), "session did not connect to expected listener");
        return Socket(::accept(socket.fd, nullptr, nullptr));
    }

    Receiver receiver(std::string id) const {
        Receiver result;
        result.source = Source::RtlTcp;
        result.name = id;
        result.id = std::move(id);
        result.host = "127.0.0.1";
        result.port = port;
        result.rtl = {0, rate, -3, 0, 197};
        result.offset = offset;
        return result;
    }
};

void tune(const Socket& peer, int frequency, bool fragmented = false) {
    constexpr std::array<uint8_t, 12> header{'R', 'T', 'L', '0', 0, 0, 0, 5, 0, 0, 0, 29};
    const timeval send_timeout{3, 0};
    require(::setsockopt(peer.fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout)) == 0,
            "could not bound loopback writes");
    if (fragmented) {
        int one = 1;
        require(::setsockopt(peer.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) == 0,
                "could not disable Nagle for fragmented header");
        peer.send(std::span{header}.first(2));
        require(!peer.readable(20), "client tuned before a complete RTL header");
        peer.send(std::span{header}.subspan(2, 3));
        require(!peer.readable(20), "client tuned before reading the tuner metadata");
        peer.send(std::span{header}.subspan(5));
    } else {
        peer.send(header);
    }
    const std::array<std::pair<uint8_t, uint32_t>, 6> commands{{
        {2, rate}, {5, uint32_t(-3)}, {9, 0}, {3, 1}, {4, 197}, {1, uint32_t(frequency + offset + rtl_shift(rate))}
    }};
    for (auto [command, value] : commands) {
        std::array<uint8_t, 5> actual{};
        peer.read(actual);
        require(actual == std::array<uint8_t, 5>{command, uint8_t(value >> 24), uint8_t(value >> 16),
                    uint8_t(value >> 8), uint8_t(value)}, "unexpected RTL tuning command");
    }
    // Feed the queued quarter-second separately; it must not reach the session.
    peer.send(std::vector<uint8_t>(rate / 2, 0));
}

std::vector<uint8_t> waveform(const char* path) {
    SF_INFO format{};
    std::unique_ptr<SNDFILE, decltype(&sf_close)> file(sf_open(path, SFM_READ, &format), sf_close);
    require(file && format.channels == 1 && format.samplerate == sample_rate &&
            (format.format & SF_FORMAT_TYPEMASK) == SF_FORMAT_WAV &&
            (format.format & SF_FORMAT_SUBMASK) == SF_FORMAT_PCM_16 &&
            format.frames == static_cast<sf_count_t>(slot), "expected generated 12 kHz mono PCM16 FT4 slot");
    std::vector<short> pcm(slot);
    require(sf_readf_short(file.get(), pcm.data(), pcm.size()) == static_cast<sf_count_t>(slot),
            "could not read FT4 fixture");
    require(std::all_of(pcm.begin(), pcm.begin() + prefix / bytes_per_tick + 1,
                        [](short value) { return value == 0; }), "FT4 fixture needs a silent lead-in");
    // Same real modulation as rtl.py: the USB filter selects the positive image.
    std::vector<uint8_t> iq(slot * bytes_per_tick, 128);
    for (size_t i = 0; i < pcm.size(); ++i) {
        const auto amplitude = uint8_t((uint16_t(pcm[i]) >> 8) ^ 128);
        // The dial lies a quarter of the rate below the center: a quarter turn
        // back per sample, I, -Q, -I, Q.
        static_assert(rtl_shift(rate) * 4 == rate && bytes_per_tick % 8 == 0);
        for (size_t j = 0; j < bytes_per_tick; j += 2) {
            const auto turn = j / 2 % 4;
            iq[i * bytes_per_tick + j + turn % 2] = turn == 0 || turn == 3 ? amplitude : uint8_t(255 - amplitude);
        }
    }
    return iq;
}

struct Capture {
    std::mutex mutex;
    std::condition_variable changed;
    size_t samples = 0;
    int starts = 0;
    int64_t first_tick = 0;
    std::vector<std::pair<int64_t, Messages>> decodes;
    bool done = false;
    std::string error;
    std::jthread worker;

    explicit Capture(Candidate pair) : worker([this, pair = std::move(pair)](std::stop_token stop) {
        try {
            run_session(pair, Mode::FT4, {
                .samples = [&](int64_t tick, std::span<const int16_t> pcm, bool first) {
                    std::lock_guard lock(mutex);
                    if (first) { if (!starts) first_tick = tick; ++starts; }
                    require(tick == first_tick + static_cast<int64_t>(samples), "noncontiguous PCM in one session");
                    samples += pcm.size();
                    changed.notify_one();
                    return true;
                },
                .decoded = [&](int64_t tick, const Messages& messages) {
                    std::lock_guard lock(mutex);
                    decodes.emplace_back(tick, messages);
                    changed.notify_one();
                }
            }, stop);
        } catch (const std::exception& failure) {
            std::lock_guard lock(mutex);
            error = failure.what();
        }
        std::lock_guard lock(mutex);
        done = true;
        changed.notify_one();
    }) {}

    void wait(auto ready, const char* reason) {
        std::unique_lock lock(mutex);
        require(changed.wait_for(lock, 3s, [&] { return done || ready(); }), reason);
        if (done && !ready()) throw std::runtime_error(error.empty() ? reason : error);
    }

    void finish() {
        wait([&] { return done; }, "session did not return promptly");
        worker.join();
    }

    void expect_stalled() {
        std::unique_lock lock(mutex);
        require(!changed.wait_for(lock, 30ms, [&] { return done; }),
                "session ended while its loopback peer was still open");
    }

    void cancel() {
        worker.request_stop();
        finish();
        require(error.empty(), "cancelling the stalled session raised an error");
    }
};

// Arrival determines the initial sample tick. Observe it, then pad to the next
// slot in sample time, without waiting for the wall clock to reach that slot.
struct Feed {
    int64_t boundary;
    size_t position;

    Feed(const Socket& peer, Capture& capture) {
        peer.send(std::vector<uint8_t>(prefix, 128));
        capture.wait([&] { return capture.samples >= 512; }, "no PCM from the odd-length IQ prefix");
        const auto tick = capture.first_tick;
        const auto length = static_cast<int64_t>(slot);
        boundary = tick + (length - tick % length) % length;
        const size_t lead = size_t(boundary - tick) * bytes_per_tick;
        position = prefix > lead ? prefix - lead : 0;
        if (lead > prefix) peer.send(std::vector<uint8_t>(lead - prefix, 128));
    }

    void send_to(const Socket& peer, std::span<const uint8_t> iq, size_t tick) {
        const size_t end = tick * bytes_per_tick;
        while (position < end) {
            const size_t count = std::min<size_t>(32767, end - position);
            peer.send(iq.subspan(position, count));
            position += count;
        }
    }
};

void exercise(const std::vector<uint8_t>& iq) {
    Listener bad, good;
    auto broken = bad.receiver("queued-bad"), healthy = good.receiver("healthy");
    const std::vector receivers{healthy, broken};
    const std::vector<HistoryEntry> history{{broken.id, Mode::FT4, dial, utc - 60, 60, 5, 3, false}};
    Request request{.mode = Mode::FT4, .dial = dial};
    Search search;
    require(search.begin(request, rank(request, receivers, history, utc), now) == Action::Start &&
            search.current()->receiver.id == broken.id, "recent activity did not rank the initial receiver first");
    const auto failed_generation = search.generation;
    {
        Capture capture(*search.current());
        auto peer = bad.accept();
        peer.send(std::array<uint8_t, 12>{'B', 'A', 'D', '!'});
        capture.finish();
        require(capture.error.find("RTL0") != std::string::npos && !capture.samples && capture.decodes.empty(),
                "bad RTL magic did not reject the receiver before capture");
        peer.expect_closed();
        require(search.failed(failed_generation, capture.error, now) == Action::Start &&
                search.current()->receiver.id == healthy.id && search.attempts == 2,
                "AUTO did not fail over to the next ranked receiver");
    }

    const auto streaming_generation = search.generation;
    const auto payload = std::span<const uint8_t>(iq);
    {
        Capture capture(*search.current());
        {
            auto peer = good.accept();
            tune(peer, dial, true);
            Feed feed(peer, capture);
            search.stream(streaming_generation, false, true);
            require(search.status == Status::Signal && search.decoded(failed_generation, true, now) == Action::None &&
                    search.status == Status::Signal, "signal or stale decode confirmed the current receiver");
            feed.send_to(peer, payload, slot * 3 / 4);
            capture.wait([&] { return capture.first_tick + int64_t(capture.samples) >=
                         feed.boundary + int64_t(slot * 2 / 3); }, "partial slot did not reach the session");
            search.lock(true);
        } // Disconnect the active stream midway through its FT4 window.
        capture.finish();
        require(capture.error.find("disconnected") != std::string::npos && capture.decodes.empty(),
                "disconnect did not leave the partial slot undecoded");
        require(search.failed(streaming_generation, capture.error, now) == Action::Start &&
                search.current()->receiver.id == healthy.id && search.current()->dial == dial &&
                search.attempts == 2 && search.generation != streaming_generation,
                "LOCK did not reconnect the same pair");
    }

    const auto reconnect_generation = search.generation;
    {
        Capture capture(*search.current());
        auto peer = good.accept();
        tune(peer, dial);
        Feed feed(peer, capture);
        feed.send_to(peer, payload, slot * 3 / 4);
        capture.wait([&] { return capture.first_tick + int64_t(capture.samples) >=
                     feed.boundary + int64_t(slot * 2 / 3); }, "locked reconnect did not resume capture");
        search.stream(reconnect_generation, false, true);
        require(search.status == Status::Signal, "reconnected stream did not report signal");

        request.dial = retuned_dial;
        request.locked = healthy.id;
        require(search.begin(request, rank(request, receivers, history, utc), now) == Action::Start &&
                search.current()->receiver.id == healthy.id && search.current()->dial == retuned_dial,
                "could not retune the locked receiver");
        capture.expect_stalled();
        capture.cancel(); // Peer stays open and sends nothing while retune cancels the old session.
        peer.expect_closed();
        require(capture.starts == 1 && capture.decodes.empty(), "retune decoded the old partial slot");
    }

    {
        const auto generation = search.generation;
        Capture capture(*search.current());
        auto peer = good.accept();
        tune(peer, retuned_dial);
        Feed feed(peer, capture);
        search.stream(generation, false, true);
        feed.send_to(peer, payload, slot);
        // Flush the demodulator's filter delay and frame rounding without EOF.
        peer.send(std::vector<uint8_t>(2048 * bytes_per_tick, 128));
        capture.wait([&] { return !capture.decodes.empty(); }, "no decode from retuned FT4 slot");
        {
            std::lock_guard lock(capture.mutex);
            const auto& [tick, messages] = capture.decodes.front();
            require(tick == feed.boundary && capture.starts == 1 &&
                    std::any_of(messages.begin(), messages.end(), [](const Message& message) {
                        return message.text == "CQ K1ABC FN42" && std::abs(message.hz - 1250) < 10;
                    }), "retuned session did not decode the fresh aligned FT4 slot");
            require(search.decoded(generation, !messages.empty(), now) == Action::None &&
                    search.status == Status::Confirmed && search.windows == 1 &&
                    search.update(now + minutes(4)) == Action::None && search.status == Status::Confirmed,
                    "current FT4 decode did not confirm and retain the receiver");
        }
        require(search.cancel() == Action::Stop && search.status == Status::Cancelled, "search did not cancel");
        require(search.decoded(generation, true, now) == Action::None && search.status == Status::Cancelled,
                "late decode changed the cancelled search");
        capture.cancel();
        peer.expect_closed();
        require(capture.decodes.size() == 1, "unexpected decoder window after retune");
    }
}
} // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    try {
        require(argc == 2, "usage: test-live GENERATED-FT4.wav");
        exercise(waveform(argv[1]));
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
