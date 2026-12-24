// Airport search to listening: the nearest receiver in reach is chosen.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "fake_rtl_tcp.hpp"
#include <fstream>
#include <iostream>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

int main(int argc,char** argv) try {
    if (argc!=2) return 2;
    const fs::path out=argv[1], root=out/"root";
    fs::remove_all(root);
    fs::create_directories(root);
    // Tower 118.500 and an 8.33 kHz approach designator 132.010 (carrier 132.008333).
    FakeRtlTcp near({{118500000,0.3},{132008333,0.3}}), far({{118500000,0.3}});
    auto profile=[](const char* name,const FakeRtlTcp& s,double lat){
        return std::string(R"({"source":"rtl_tcp","name":")")+name+R"(","host":"127.0.0.1","port":)"+std::to_string(s.port)+
               R"(,"low":24000000,"high":1766000000,"rate":240000,"lat":)"+std::to_string(lat)+R"(,"lon":101.70})";
    };
    std::ofstream(root/"receivers.json")<<"["<<profile("Far RTL",far,7.2)<<","<<profile("Near RTL",near,2.84)<<"]";
    std::ofstream(root/"airband.tsv")<<"# Lab\nA\tWMKK\tKUL\t2.7456\t101.7100\tKuala Lumpur International Airport\n"
        "F\tTWR\t118500000\tLUMPUR TWR\nF\tA/D\t132010000\tLUMPUR APP\n"
        "A\tWMKP\tPEN\t5.2971\t100.2770\tPenang International Airport\nF\tTWR\t118100000\tPENANG TWR\n";
    Display display;
    Controller vm({.root=root,.no_usb=true,.no_directory=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& v=m.listen;
    const auto& a=v.air;
    auto check=[&](bool ok,const char* why){if (!ok) throw std::runtime_error(std::string(why)+": "+a.status+" "+v.status+" "+m.hint);};
    auto keys=[&](std::string_view input){ for (char c:input) vm.key(c); };
    auto until=[&](auto predicate,const char* why){
        const auto end=std::chrono::steady_clock::now()+10s;
        do { vm.tick(); lv_timer_handler(); if (predicate()) return; std::this_thread::sleep_for(8ms); }
        while (std::chrono::steady_clock::now()<end);
        check(false,why);
    };
    auto shot=[&](std::string name){
        for (bool light:{false,true}) {
            if (m.light!=light) keys("t");
            vm.tick(); lv_timer_handler(); lv_refr_now(nullptr);
            display.screenshot((out/(name+(light?"-light.png":"-dark.png"))).string());
        }
    };
    keys("l"); vm.tick();
    keys("a"); check(v.panel==ListenView::Panel::Airport && a.typing,"A did not open airport search");
    keys("wm");
    vm.tick(); lv_timer_handler(); lv_refr_now(nullptr);
    display.screenshot((out/"air-search-dark.png").string()); // T would be typed here
    keys("\r");
    check(!a.typing && !a.current() && a.results.size()==2,"prefix search did not list both airports");
    shot("air-list");
    keys("a"); keys("kul\r");
    check(a.current() && a.current()->ident=="WMKK","IATA code did not open the card");
    shot("air-card");
    keys("7");
    check(v.panel==ListenView::Panel::Main && v.preset.tuning.dial==118500000 && v.preset.tuning.demod==Demod::AM,"tower not tuned");
    check(v.label=="WMKK TWR" && v.pinned.find(std::to_string(near.port))!=std::string::npos,"nearest receiver not pinned");
    until([&]{return v.state==ListenView::State::Live;},"no tower audio");
    check(near.last_center==118560000 && far.connections==0,"far receiver used or wrong RF");
    shot("air-listen");
    keys("6");
    check(v.preset.tuning.dial==132008333 && v.label=="WMKK A/D","Next did not tune the 8.33 kHz carrier");
    until([&]{return v.state==ListenView::State::Live && near.last_center==132068333;},"no approach audio");
    // Manual tuning leaves the airport card and its receiver pin.
    keys("c"); check(v.label.empty() && v.pinned.empty() && v.preset.tuning.dial==132025000,"manual step kept the pin");
    keys("8"); check(v.state==ListenView::State::Setup,"stop");
    // An airport out of reach of every receiver explains instead of connecting.
    keys("a"); keys("WMKP\r"); keys("7");
    check(v.panel==ListenView::Panel::Airport && a.status.starts_with("No receiver within"),"out-of-reach airport connected");
    shot("air-none");
    keys("\033"); check(v.panel==ListenView::Panel::Main,"Esc did not leave the airport");
    keys("arjtt"); check(m.entry=="RJTT" && !m.quit,"T typed as theme or Q as quit");
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
