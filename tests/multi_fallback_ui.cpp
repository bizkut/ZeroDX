// Multi with a receiver that streams slower than it claims (measured live on
// public SpyServers): Automatic stops it within seconds and moves on to the
// next receiver; a receiver chosen with 4 Source reports why and stays put.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "fake_rtl_tcp.hpp"
#include <fstream>
#include <iostream>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

int main(int, char** argv) try {
    const fs::path root = fs::path(argv[1]) / "root";
    fs::remove_all(root);
    fs::create_directories(root);
    FakeRtlTcp slow({}), fast({}), band({});
    slow.pace = FakeRtlTcp::rate * 2 / 5; // 96 of 240 kS/s
    auto profile = [](const char* name, int port) {
        return std::string(R"({"source":"rtl_tcp","name":")") + name + R"(","host":"127.0.0.1","port":)" +
               std::to_string(port) + R"(,"low":100000,"high":1766000000,"rate":240000,"hf_verified":true})";
    };
    std::ofstream(root / "receivers.json") << "[" << profile("Slow", slow.port) << "," << profile("Fast", fast.port)
                                            << "," << profile("Band", band.port) << "]";
    Display display;
    Controller vm({.root = root, .no_usb = true, .no_directory = true});
    Screen screen(vm);
    const auto& m = vm.model;
    const auto& v = m.multi;
    auto check = [&](bool ok, const std::string& why) {
        if (!ok) throw std::runtime_error(why + ": [" + v.name + "] " + v.status);
    };
    auto keys = [&](std::string_view s) { for (char c : s) vm.key(c); };
    auto until = [&](auto predicate, const char* why) {
        const auto end = std::chrono::steady_clock::now() + 20s;
        do { vm.tick(); lv_timer_handler(); if (predicate()) return; std::this_thread::sleep_for(10ms); }
        while (std::chrono::steady_clock::now() < end);
        check(false, why);
    };
    // Automatic: Slow first (profile order), then Fast.
    keys("u");
    check(m.page == Page::Multi && v.selected.empty(), "Multi did not open on Automatic");
    keys("7");
    until([&] { return v.running && v.name.ends_with("Slow"); }, "Automatic did not start on the first receiver");
    until([&] { return v.running && v.name.ends_with("Fast") && v.rate == FakeRtlTcp::rate; },
          "Automatic did not move on from the slow receiver");
    check(slow.connections == 1 && fast.connections == 1, "unexpected connections");
    std::this_thread::sleep_for(3s);
    vm.tick();
    check(v.running && v.name.ends_with("Fast"), "the full-rate receiver did not keep running");
    keys("k");
    until([&] { return !v.running; }, "Multi did not stop");
    // Chosen with 4 Source: the slow receiver reports why and is not replaced.
    for (int i = 0; i < 4 && !v.selected.ends_with(std::to_string(slow.port)); ++i) keys("x");
    check(v.selected.ends_with(std::to_string(slow.port)), "could not choose the slow receiver");
    keys("7");
    until([&] { return !v.running && !v.pending && v.status.find("too slow for Multi") != std::string::npos; },
          "chosen slow receiver did not report it is too slow");
    check(v.name.ends_with("Slow") && fast.connections == 1, "a chosen receiver was silently replaced");
    std::cout << "Multi: slow receiver left automatically, chosen one reported (" << v.status << ")\n";
    // Band key cycles 20 m -> 40 m -> 30 m -> 20 m on the setup page, and a
    // 40 m start tunes the receiver to the 40 m split center. The chosen
    // receiver stays on the slow profile; cycle Source to the Band receiver.
    keys("6");
    check(v.band == 1, "band key did not select 40 m");
    keys("6");
    check(v.band == 2, "band key did not select 30 m");
    keys("6");
    check(v.band == 0, "band key did not cycle back to 20 m");
    for (int i = 0; i < 4 && !v.selected.ends_with(std::to_string(band.port)); ++i) keys("x");
    check(v.selected.ends_with(std::to_string(band.port)), "could not choose the band receiver");
    keys("6");
    check(v.band == 1, "band key did not select 40 m again");
    keys("7");
    until([&] { return v.running && band.last_center != 0; }, "40 m Multi did not tune the receiver");
    check(band.last_center == 7060000, "40 m Multi did not tune the 40 m split center");
    keys("k");
    until([&] { return !v.running; }, "40 m Multi did not stop");
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
