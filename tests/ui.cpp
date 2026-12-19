#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace zdx;
using namespace std::chrono;
namespace fs = std::filesystem;

int main(int argc, char** argv) try {
    if (argc != 3) return 2;
    auto root = fs::path(argv[1]);
    fs::create_directories(root / "recordings");
    fs::copy_file(argv[2], root / "recordings/test.wav", fs::copy_options::overwrite_existing);
    Display display;
    Controller vm({.root=root,.mode=Mode::FT4,.offline=true,.no_usb=true});
    auto screen = std::make_unique<Screen>(vm);
    auto save = [&](std::string name) {
        vm.tick();
        lv_timer_handler();
        lv_refr_now(nullptr);
        display.screenshot((root / (name + ".png")).string());
    };
    auto keys = [&](std::string_view input) { for (int key : input) vm.key(key); };
    if (vm.model.light) keys("t");
    save("home");
    keys("t"); save("light"); keys("t");
    keys("\r"); save("empty");
    if (vm.model.search.status != Status::Failed) throw std::runtime_error("unexpected receiver");
    keys("op"); save("files");
    keys("\r");
    const auto generation = vm.model.search.generation;
    bool seen = false;
    auto deadline = steady_clock::now() + seconds(12);
    while (steady_clock::now() < deadline && vm.model.search.status == Status::Replay) {
        vm.tick();
        lv_timer_handler();
        if (!seen && vm.model.tick >= 30000) {
            seen = true;
            keys("w"); save("radio"); keys("t"); save("radio-light"); keys("t");
            keys("rsu"); save("sources"); keys("\033");
            keys("o47448");
            if (vm.model.page!=Page::Settings || vm.model.selected!=about_row || vm.model.search.status!=Status::Replay)
                throw std::runtime_error("App information interrupted playback or lost its return row");
            keys("8");
            if (vm.model.search.generation != generation) throw std::runtime_error("navigation restarted receiver");
        }
        std::this_thread::sleep_for(milliseconds(10));
    }
    const auto& m = vm.model;
    if (!seen || m.search.status != Status::Finished || m.rows.empty() || m.rows.front().text != "CQ K1ABC FN42")
        throw std::runtime_error("replay decode failed: " + m.search.note);
    save("decode"); keys("g"); save("map"); keys("\033 "); save("expanded"); keys(" \r"); save("detail");
    keys("\033to"); save("settings"); keys("h"); save("help"); keys("\033d14074000"); save("dial");
    if (m.search.generation != generation || m.page != Page::Dial || m.entry != "14074000")
        throw std::runtime_error("lost tuning or page state");
    return 0;
} catch (const std::exception& ex) { std::cerr << ex.what() << '\n'; return 1; }
