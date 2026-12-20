#include "core/recording.hpp"
#include "core/session.hpp"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <future>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace zdx;
using namespace std::chrono;

void require(bool condition, const char* error) {
    if (!condition) throw std::runtime_error(error);
}

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        auto prefix = (std::filesystem::temp_directory_path() / "zerodx-session-XXXXXX").string();
        require(mkdtemp(prefix.data()) != nullptr, "could not create test directory");
        path = prefix;
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void replay(int pitch) {
    TempDir temp;
    constexpr int64_t first_tick = 1573470075000LL * 12 + 7;
    // TEST at 30 WPM, with no trailing silence: EOF must flush the final T.
    constexpr int unit = sample_rate * 6 / (5 * 30);
    std::vector<int16_t> audio(sample_rate / 4);
    const std::string_view morse = "- . ... -";
    for (size_t i = 0; i < morse.size(); ++i) {
        if (morse[i] == ' ') {
            audio.resize(audio.size() + 3 * unit);
            continue;
        }
        if (i && morse[i - 1] != ' ') audio.resize(audio.size() + unit);
        for (int j = 0; j < (morse[i] == '-' ? 3 : 1) * unit; ++j)
            audio.push_back(static_cast<int16_t>(6000 * std::sin(2 * std::numbers::pi * pitch * j / sample_rate)));
    }
    const auto path = temp.path / "cw.wav";
    write_audio(path, {"test", 14060000, "CW", false}, first_tick, audio);
    Candidate candidate;
    candidate.receiver.source = Source::Replay;
    candidate.receiver.host = path.string();
    candidate.dial = 14060000;
    candidate.cw_tone = pitch;

    std::string cw;
    size_t consumed = 0;
    const auto start = steady_clock::now();
    run_session(candidate, Mode::CW, {
        .samples = [&](int64_t tick, std::span<const int16_t> pcm, bool first) {
            require(tick == first_tick + static_cast<int64_t>(consumed), "replay lost capture ticks");
            require(first == (consumed == 0), "replay segment flag invalid");
            require(consumed + pcm.size() <= audio.size() &&
                    std::ranges::equal(pcm, std::span(audio).subspan(consumed, pcm.size())), "replay PCM mismatch");
            consumed += pcm.size();
            return true;
        },
        .decoded = [&](int64_t tick, const Messages& messages) {
            require(tick >= first_tick && tick <= first_tick + static_cast<int64_t>(consumed), "CW lost capture ticks");
            for (const auto& message : messages) {
                require(message.hz==pitch,"incorrect CW pitch in message");
                cw += message.text;
            }
        },
    }, {});
    require(consumed == audio.size() && cw == "TEST", "replay did not decode and flush CW");
    require(steady_clock::now() - start >= duration<double>(double(audio.size()) / sample_rate) - milliseconds(10),
            "replay ran faster than real time");

    int blocks = 0;
    run_session(candidate, Mode::CW, {
        .samples = [&](int64_t, std::span<const int16_t>, bool) { ++blocks; return false; },
        .decoded = [](int64_t, const Messages&) { throw std::runtime_error("CW published after sink stop"); },
    }, {});
    require(blocks == 1, "replay continued after sink stop");

    // The live pitch (the app's cursor) overrides the candidate's and is
    // followed mid-stream: it moves to the signal in the first block.
    std::atomic<int> live{1500};
    candidate.cw_tone = 1500;
    cw.clear();
    run_session(candidate, Mode::CW, {
        .samples = [&](int64_t, std::span<const int16_t>, bool first) { if (first) live = pitch; return true; },
        .decoded = [&](int64_t, const Messages& messages) {
            for (const auto& message : messages) {
                require(message.hz == pitch, "CW message not at the live pitch");
                cw += message.text;
            }
        },
        .cw_tone = &live,
    }, {});
    require(cw == "TEST", "CW decoder did not follow the live pitch");
}

// Two stations: TEST at 700 Hz, then CQ at 1200 Hz. Decoding at 700 Hz the
// pitch moves to 1200 Hz between them: both words decode, each at its pitch.
void retune_mid_stream() {
    TempDir temp;
    constexpr int unit = sample_rate * 6 / (5 * 30);
    std::vector<int16_t> audio(sample_rate / 4);
    auto key = [&](std::string_view morse, int pitch) {
        for (size_t i = 0; i < morse.size(); ++i) {
            if (morse[i] == ' ') { audio.resize(audio.size() + 3 * unit); continue; }
            if (i && morse[i - 1] != ' ') audio.resize(audio.size() + unit);
            for (int j = 0; j < (morse[i] == '-' ? 3 : 1) * unit; ++j)
                audio.push_back(static_cast<int16_t>(6000 * std::sin(2 * std::numbers::pi * pitch * j / sample_rate)));
        }
    };
    key("- . ... -", 700);
    audio.resize(audio.size() + 10 * unit);
    const size_t boundary = audio.size();
    audio.resize(audio.size() + sample_rate / 2);
    key("-.-. --.-", 1200);
    const auto path = temp.path / "two.wav";
    write_audio(path, {"test", 14060000, "CW", false}, 0, audio);
    Candidate candidate;
    candidate.receiver.source = Source::Replay;
    candidate.receiver.host = path.string();
    candidate.dial = 14060000;
    std::atomic<int> live{700};
    std::string text;
    std::vector<float> pitches;
    size_t consumed = 0;
    run_session(candidate, Mode::CW, {
        .samples = [&](int64_t, std::span<const int16_t> pcm, bool) {
            consumed += pcm.size();
            if (consumed >= boundary) live = 1200;
            return true;
        },
        .decoded = [&](int64_t, const Messages& messages) {
            for (const auto& message : messages) { text += message.text; pitches.push_back(message.hz); }
        },
        .cw_tone = &live,
    }, {});
    require(text == "TESTCQ" || text == "TEST CQ", "CW pitch change mid-stream lost a word");
    require(pitches.front() == 700 && pitches.back() == 1200, "CW messages not tagged with the pitch they were decoded at");
}

struct Socket {
    int fd;
    ~Socket() { if (fd >= 0) ::close(fd); }
};

bool readable(int fd, milliseconds timeout) {
    pollfd pfd{fd, POLLIN, 0};
    return ::poll(&pfd, 1, static_cast<int>(timeout.count())) > 0;
}

void cancelled_receiver() {
    Socket listener{::socket(AF_INET, SOCK_STREAM, 0)};
    require(listener.fd >= 0, "could not create loopback socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    require(::bind(listener.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
            ::listen(listener.fd, 1) == 0, "could not bind loopback socket");
    socklen_t length = sizeof(address);
    require(::getsockname(listener.fd, reinterpret_cast<sockaddr*>(&address), &length) == 0, "could not read loopback port");
    Candidate candidate;
    candidate.receiver.source = Source::RtlTcp;
    candidate.receiver.host = "127.0.0.1";
    candidate.receiver.port = ntohs(address.sin_port);
    candidate.dial = 14074000;

    // Advertised receivers must not connect to a loopback address. Manual ones may.
    candidate.receiver.public_directory = true;
    bool rejected = false;
    try {
        run_session(candidate, Mode::FT8, {}, {});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected && !readable(listener.fd, milliseconds(0)), "public-listed receiver reached loopback");
    candidate.receiver.public_directory = false;

    std::promise<void> finished;
    auto result = finished.get_future();
    std::jthread client([&](std::stop_token stop) {
        try {
            run_session(candidate, Mode::FT8, {}, stop);
            finished.set_value();
        } catch (...) {
            finished.set_exception(std::current_exception());
        }
    });
    require(readable(listener.fd, seconds(1)), "session did not connect to loopback");
    Socket peer{::accept(listener.fd, nullptr, nullptr)};
    require(peer.fd >= 0, "could not accept loopback connection");
    const std::array<char, 12> header{'R', 'T', 'L', '0'};
    require(::send(peer.fd, header.data(), header.size(), 0) == static_cast<ssize_t>(header.size()), "could not send rtl_tcp header");
    // Wait for all five auto-gain commands, then leave the sample read stalled.
    std::array<char, 25> commands;
    size_t received = 0;
    while (received < commands.size()) {
        require(readable(peer.fd, seconds(1)), "session did not configure rtl_tcp");
        const auto n = ::recv(peer.fd, commands.data() + received, commands.size() - received, 0);
        require(n > 0, "receiver disconnected during setup");
        received += n;
    }
    client.request_stop();
    require(result.wait_for(milliseconds(500)) == std::future_status::ready, "stop did not interrupt stalled TCP read");
    result.get();
    char byte;
    require(readable(peer.fd, milliseconds(500)) && ::recv(peer.fd, &byte, 1, 0) == 0, "session left TCP connection open");
}
} // namespace

int main() {
    retune_mid_stream();
    try {
        replay(700);
        replay(1250);
        cancelled_receiver();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
