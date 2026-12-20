// Driven by listen_refusal.py, which runs a refusing and a streaming fake KiwiSDR.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include <chrono>
#include <iostream>
#include <thread>

using namespace zdx;
using namespace std::chrono_literals;

int main(int argc, char** argv) try {
    if (argc != 2) return 2;
    Display display;
    using State = ListenView::State;
    Controller vm({.root = argv[1], .no_usb = true, .no_directory = true});
    Screen screen(vm);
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
