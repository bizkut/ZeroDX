#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include <chrono>
#include <iostream>
#include <thread>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

int main(int argc,char** argv) try {
    if (argc!=3) return 2;
    const fs::path root=argv[1],shots=argv[2];
    Display display;
    {
        Controller offline({.root=root,.offline=true,.no_usb=true});
        offline.key('u'); offline.key('7'); offline.tick();
        const auto& state=offline.model.multi;
        if (state.running || state.pending || state.status.empty())
            throw std::runtime_error("Offline session accepted a network receiver");
    }
    Controller vm({.root=root,.no_usb=true,.no_directory=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& v=m.multi;
    auto check=[&](bool ok,const char* why){if (!ok) throw std::runtime_error(std::string(why)+": "+v.status+" "+m.hint);};
    auto keys=[&](std::string_view s){for (char c:s) vm.key(c);};
    auto until=[&](auto predicate){
        auto end=std::chrono::steady_clock::now()+21s;
        do {
            vm.tick();lv_timer_handler();
            if (predicate()) return;
            if (!v.running && !v.pending && !v.status.empty()) break;
            std::this_thread::sleep_for(8ms);
        } while (std::chrono::steady_clock::now()<end);
        check(false,"Dashboard timeout");
    };
    auto shot=[&](std::string name){
        for (bool light:{false,true}) {
            if (m.light!=light) keys("t");
            vm.tick();lv_timer_handler();lv_refr_now(nullptr);
            display.screenshot((shots/(name+(light?"-light.png":"-dark.png"))).string());
        }
    };
    shot("home");keys("u4");
    check(m.page==Page::Multi && v.selected=="bench","source compatibility");shot("source");
    keys("45");check(v.picking && v.selected.empty(),"Modes did not open the picker");
    keys("6565656");check(v.mask==8,"must retain at least one channel");
    keys("555565656");shot("modes");keys("8");
    check(v.mask==15 && !v.picking,"channel toggles");
    // One JS8 channel at a time: JS8 Slow is refused while JS8 Normal is on;
    // with Normal off it is accepted (row 1 JS8, row 4 JS8 Slow).
    keys("5");check(v.picking,"picker");
    while (v.channel!=4) keys("5");
    keys("6");check(v.mask==15 && m.hint.starts_with("One JS8 speed"),"a second JS8 channel was allowed");
    while (v.channel!=1) keys("4");
    keys("6");check(v.mask==13,"JS8 Normal did not turn off");
    while (v.channel!=4) keys("5");
    keys("6");check(v.mask==(13u|16u),"JS8 Slow alone was refused");
    while (v.channel!=4) keys("5");
    keys("6");
    while (v.channel!=1) keys("4");
    keys("6");keys("8");check(v.mask==15 && !v.picking,"default channels not restored");
    keys("78");vm.tick();check(!v.pending && !v.running,"cancelled startup connected");
    keys("7");until([&]{return v.rate==48000;});
    check(v.running && !m.search.active(),"unexpected parallel single-mode session");
    keys("55");check(v.channel==2,"FT4 selection");
    until([&]{return v.activity[2].messages>0;});
    check(v.activity[2].recent.front().text=="CQ K1ABC FN42","unexpected message");
    shot("dashboard");keys("6");shot("message");keys("6");
    check(v.channel==3 && v.reading,"reader mode selection");shot("waiting");
    keys("88");until([&]{return !v.running;});
    check(v.status=="Stopped" && !v.stopping,"session did not stop");
    keys("8");check(m.page==Page::Home,"dashboard back");
    return 0;
} catch (const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
