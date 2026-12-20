// Driven by listen_refusal.py, which runs a refusing and a streaming fake KiwiSDR.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include <chrono>
#include <iostream>
#include <thread>

using namespace zdx;
using namespace std::chrono_literals;

int main(int argc, char** argv) try {
    if (argc != 2 && argc != 3) return 2;
    Display display;
    using State = ListenView::State;
    Controller vm({.root = argv[1], .no_usb = true, .no_directory = true});
    Screen screen(vm);
    if (argc == 3) {
        // Digital search (FT8 from D). "digital-move": both receivers reachable;
        // the search, quiet on the good one, tries the refusing one and goes back.
        // "digital": the other receiver is unreachable, so the first search ends.
        // Ranking excludes a failed receiver for 60 s (core/ranking.cpp
        // cooldown); after that, only the session's refusal list keeps a new
        // start from trying the refusing one again.
        const auto& s = vm.model.search;
        auto fail = [&](const char* why) { throw std::runtime_error(std::string(why) + ": " + s.note); };
        auto until = [&](auto predicate, const char* why, std::chrono::seconds limit = 20s) {
            const auto end = std::chrono::steady_clock::now() + limit;
            do { vm.tick(); lv_timer_handler(); if (predicate()) return; std::this_thread::sleep_for(10ms); }
            while (std::chrono::steady_clock::now() < end);
            fail(why);
        };
        auto on = [&](const char* id) { // streaming from receiver id
            return s.current() && s.current()->receiver.id == id &&
                   (s.status == Status::Streaming || s.status == Status::Signal);
        };
        auto dial = [&] {
            vm.key('d');
            for (int i = 0; i < 16; ++i) vm.key(8);
            for (char c : std::string_view("14074000\r")) vm.key(c);
        };
        dial();
        until([&] { return on("kiwi-refuse"); }, "the search did not reach the refusing receiver", 40s);
        if (std::string_view(argv[2]) == "digital-move") {
            until([&] { return on("kiwi-good"); }, "the search did not move on from the refusing receiver");
            return 0;
        }
        until([&] { return s.status == Status::Failed; }, "the first search did not end");
        const auto cooled = std::chrono::steady_clock::now() + 62s;
        until([&] { return std::chrono::steady_clock::now() >= cooled; }, "cooldown wait", 70s);
        dial();
        until([&] { return s.status == Status::Failed && s.note.find("refuses app connections") == std::string::npos; },
              "the second search did not end on the unreachable receiver");
        return 0;
    }
    const auto& v = vm.model.listen;
    auto check = [&](bool ok, const char* why) {
        if (!ok) throw std::runtime_error(std::string(why) + ": " + v.status);
    };
    auto keys = [&](std::string_view s) { for (char c : s) vm.key(c); };
    auto until = [&](auto predicate, const char* why) {
        const auto end = std::chrono::steady_clock::now() + 20s;
        do { vm.tick(); lv_timer_handler(); if (predicate()) return; std::this_thread::sleep_for(10ms); }
        while (std::chrono::steady_clock::now() < end);
        check(false, why);
    };
    auto on = [&](const char* id) { return v.source && v.source->receiver.id == id; };
    keys("l");
    check(v.selected.empty(), "Listen did not open on Automatic");
    // Automatic tries the refusing receiver first; its refusal mid-stream moves on.
    keys("7");
    until([&] { return v.state == State::Live && on("kiwi-refuse"); }, "Automatic did not start on the first receiver");
    until([&] { return v.state == State::Live && on("kiwi-good") && v.status.empty(); },
          "Automatic did not move on from the refusing receiver");
    // A new start in the same session skips the refusing receiver.
    keys("8");
    until([&] { return v.state == State::Setup; }, "Listen did not stop");
    keys("7");
    until([&] { return v.state == State::Live; }, "second start did not connect");
    check(on("kiwi-good"), "Automatic chose a receiver that refused apps this session");
    keys("8");
    until([&] { return v.state == State::Setup; }, "Listen did not stop");
    // Chosen with 6 Source: the refusal is reported and the receiver kept.
    for (int i = 0; i < 4 && v.selected != "kiwi-refuse"; ++i) keys("6");
    check(v.selected == "kiwi-refuse", "could not choose the refusing receiver");
    keys("7");
    until([&] { return v.state == State::Setup && v.status.find("refuses app connections") != std::string::npos; },
          "a chosen refusing receiver did not report the refusal");
    check(v.selected == "kiwi-refuse", "a chosen receiver was silently replaced");
    keys("88");
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
