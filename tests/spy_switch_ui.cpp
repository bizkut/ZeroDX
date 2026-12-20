// A restricted SpyServer (no control, visitors may tune only 14.060-14.078
// MHz) streams FT8 on 14.074 MHz. The app learns the window from the
// server's sync message; A then RTTY, whose dials are all outside it, must
// say the receiver can't tune RTTY and never ask the server for 14.080 MHz.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <thread>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {
constexpr uint32_t version = 0x020006a4, window_low = 14'060'000, window_high = 14'078'000;

std::vector<uint8_t> words(std::initializer_list<uint32_t> values) {
    std::vector<uint8_t> out;
    for (auto v : values)
        for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i)));
    return out;
}

std::vector<uint8_t> message(uint32_t type, const std::vector<uint8_t>& body, uint32_t stream = 0, uint32_t seq = 0) {
    auto out = words({version, type, stream, seq, uint32_t(body.size())});
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

bool read_exact(int fd, void* data, size_t size) {
    auto* p = static_cast<uint8_t*>(data);
    while (size) {
        const auto n = recv(fd, p, size, 0);
        if (n <= 0) return false;
        p += n;
        size -= size_t(n);
    }
    return true;
}

struct FakeSpy {
    int fd = -1, port = 0;
    std::atomic<bool> done{false};
    std::mutex mutex;
    std::set<uint32_t> requested; // IQ center frequencies asked for
    std::jthread thread;
    FakeSpy() {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(fd, (sockaddr*)&a, sizeof a) || listen(fd, 4)) throw std::runtime_error("bind");
        socklen_t n = sizeof a;
        getsockname(fd, (sockaddr*)&a, &n);
        port = ntohs(a.sin_port);
        thread = std::jthread([this] { while (!done) serve(); });
    }
    ~FakeSpy() { done = true; shutdown(fd, SHUT_RDWR); close(fd); }
    static void put(int c, const std::vector<uint8_t>& bytes) { send(c, bytes.data(), bytes.size(), MSG_NOSIGNAL); }
    static std::vector<uint8_t> sync(uint32_t center) {
        // control 0, gain 0, device center, IQ center, FFT center, then the
        // allowed IQ and FFT center ranges.
        return message(1, words({0, 0, 14'068'000, center, 14'068'000, window_low, window_high, window_low, window_high}));
    }
    void serve() {
        const int c = accept(fd, nullptr, nullptr);
        if (c < 0) return;
        uint32_t head[2];
        std::vector<uint8_t> body;
        if (!read_exact(c, head, 8) || head[1] > 256) { close(c); return; }
        body.resize(head[1]);
        read_exact(c, body.data(), body.size());
        // Airspy HF+, 192 kS/s, decimation up to 5 stages, 0.5-30 MHz, int16 IQ.
        put(c, message(0, words({2, 1, 192'000, 192'000, 5, 0, 0, 500'000, 30'000'000, 16, 1, 0})));
        put(c, sync(14'068'000));
        uint32_t center = 0;
        bool streaming = false;
        // Commands until streaming is enabled; the real client refuses an
        // out-of-window center before sending any.
        while (!streaming && read_exact(c, head, 8) && head[1] <= 256) {
            body.resize(head[1]);
            if (!read_exact(c, body.data(), body.size())) break;
            if (head[0] != 2 || body.size() < 8) continue;
            const uint32_t setting = body[0] | body[1] << 8 | body[2] << 16 | uint32_t(body[3]) << 24;
            const uint32_t value = body[4] | body[5] << 8 | body[6] << 16 | uint32_t(body[7]) << 24;
            if (setting == 101) { center = value; std::lock_guard g(mutex); requested.insert(value); }
            if (setting == 1 && value) streaming = true;
        }
        if (streaming) {
            put(c, sync(center));
            // Silent int16 IQ at 12 kS/s, paced in real time.
            const std::vector<uint8_t> silence(4 * 1200, 0);
            for (uint32_t seq = 0; !done; ++seq) {
                put(c, message(101, silence, 1, seq));
                std::this_thread::sleep_for(100ms);
                if (send(c, nullptr, 0, MSG_NOSIGNAL) < 0) break;
            }
        }
        close(c);
    }
    bool asked(uint32_t hz) { std::lock_guard g(mutex); return requested.count(hz) != 0; }
};
} // namespace

int main(int, char** argv) try {
    const fs::path root = fs::path(argv[1]) / "root";
    fs::remove_all(root);
    fs::create_directories(root);
    FakeSpy spy;
    std::ofstream(root / "receivers.json") << R"([{"source":"spy","name":"Fake Spy","host":"127.0.0.1","port":)"
                                           << spy.port << "}]";
    Display display;
    Controller vm({.root = root, .no_usb = true, .no_directory = true});
    Screen screen(vm);
    const auto& m = vm.model;
    const auto& s = m.search;
    auto check = [&](bool ok, const std::string& why) {
        if (!ok) throw std::runtime_error(why + ": " + s.note + " / " + m.hint);
    };
    auto keys = [&](std::string_view input) { for (char c : input) vm.key(c); };
    auto until = [&](auto predicate, const char* why, std::chrono::seconds limit = 20s) {
        const auto end = std::chrono::steady_clock::now() + limit;
        do { vm.tick(); lv_timer_handler(); if (predicate()) return; std::this_thread::sleep_for(8ms); }
        while (std::chrono::steady_clock::now() < end);
        check(false, why);
    };
    // FT8 on 14.074 MHz, inside the window.
    keys("d");
    check(m.page == Page::Dial, "D did not open the dial entry");
    for (int i = 0; i < 16; ++i) vm.key(8);
    keys("14074000\r");
    until([&] { return s.current() && (s.status == Status::Streaming || s.status == Status::Signal); },
          "FT8 did not stream from the fake SpyServer");
    check(s.current()->dial == 14'074'000, "FT8 not on 14.074 MHz");
    until([&] { return !m.receivers.empty() && m.receivers.front().high <= window_high + 3100; },
          "the server's tuning window was not learned");
    // A, then RTTY.
    keys("a");
    check(m.page == Page::Modes, "A did not open the mode list");
    const int row = int(std::ranges::find(mode_order, Mode::RTTY) - std::begin(mode_order));
    for (int i = 0; i < 40 && m.mode_row != row; ++i) keys("x");
    keys("\r");
    check(s.request.mode == Mode::RTTY, "mode did not change to RTTY");
    check(m.hint.find("can't tune RTTY") != std::string::npos, "no message that the receiver can't tune RTTY");
    until([&] { return s.status == Status::Failed; }, "RTTY search did not end");
    check(s.note == "No compatible receiver", "RTTY search tried an incompatible receiver");
    std::this_thread::sleep_for(300ms);
    check(!spy.asked(14'080'000), "the server was asked for 14.080 MHz outside its window");
    std::cout << "restricted SpyServer: window learned, RTTY switch refused before connecting\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
