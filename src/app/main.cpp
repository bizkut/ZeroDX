#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "tools/hf.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {
volatile std::sig_atomic_t exiting = 0;
void quit(int) { exiting = 1; }
}

int main(int argc, char** argv) try {
    using namespace zdx;
    using namespace std::chrono;
    if (argc > 1 && std::string_view(argv[1]) == "--hf") return hf_command(argc-2,argv+2);
    Launch launch;
    if (const char* dir = std::getenv("XDG_CONFIG_HOME")) launch.root = std::filesystem::path(dir) / "zerodx";
    else if (const char* home = std::getenv("HOME")) launch.root = std::filesystem::path(home) / ".config/zerodx";
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--help") {
            std::cout << "ZeroDX [--offline] [--no-usb] [--no-directory] [--mode NAME] [--replay file.wav] [--config dir]\n"
                         "  modes:";
            for (Mode mode : mode_order) std::cout << ' ' << mode_key(mode);
            std::cout << '\n';
            std::cout << "ZeroDX --hf " << hf_usage << '\n';
            return 0;
        }
        if (arg == "--offline") launch.offline = true;
        else if (arg == "--no-usb") launch.no_usb = true;
        else if (arg == "--no-directory") launch.no_directory = true;
        else if (arg == "--replay" && i+1 < argc) launch.replay = argv[++i];
        else if (arg == "--config" && i+1 < argc) launch.root = argv[++i];
        else if (arg == "--mode" && i+1 < argc) {
            const std::string_view name = argv[++i];
            const auto it = std::ranges::find(mode_order, name, mode_key);
            if (it == std::end(mode_order)) throw std::invalid_argument("invalid mode");
            launch.mode = *it;
        } else throw std::invalid_argument("Unrecognized or incomplete option; see --help");
    }
    if (launch.root.empty()) throw std::runtime_error("missing configuration directory");
    std::filesystem::create_directories(launch.root);
    std::signal(SIGINT, quit);
    std::signal(SIGTERM, quit);
    Display display;
    Controller vm(launch);
    auto view = std::make_unique<Screen>(vm);
    while (!exiting && !vm.model.quit) {
        bool capture = false;
        for (int i = 0; i < 24; ++i) {
            int key = display.key();
            if (!key) break;
            if (key == '`') capture = true;
            else vm.key(key);
        }
        vm.escape_progress(display.escape_progress());
        vm.tick();
        auto delay = lv_timer_handler();
        if (capture) {
            lv_refr_now(nullptr);
            auto name = std::to_string(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
            display.screenshot((launch.root / (name + ".png")).string());
            vm.notify("Screenshot saved");
        }
        std::this_thread::sleep_for(milliseconds(std::clamp<uint32_t>(delay, 2, 15)));
    }
    return 0;
} catch (const std::exception& ex) {
    std::cerr << "ZeroDX: " << ex.what() << '\n';
    return 1;
}
