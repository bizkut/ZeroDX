// Beacon ID from a recorded NDB (USB at the carrier) replayed in Listen.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "core/recording.hpp"
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <numbers>
#include <random>
#include <thread>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

int main(int argc,char** argv) try {
    if (argc!=2) return 2;
    const fs::path out=argv[1], root=out/"root";
    fs::remove_all(root);
    fs::create_directories(root/"recordings");
    // 24 s: "XYZ" at 7 wpm on 1020 Hz three times, in noise.
    const std::map<char,const char*> morse{{'X',"-..-"},{'Y',"-.--"},{'Z',"--.."}};
    std::vector<int16_t> pcm(24*sample_rate);
    std::mt19937 rng(3);
    std::normal_distribution<double> noise(0,700);
    for (auto& s:pcm) s=int16_t(std::lround(noise(rng)));
    const int unit=int(1.2/7*sample_rate);
    for (int r=0;r<3;++r) {
        size_t at=size_t((0.5+r*7.8)*sample_rate);
        for (char c:std::string("XYZ")) {
            for (const char* e=morse.at(c);*e;++e) {
                const int length=*e=='.'?unit:3*unit;
                for (size_t i=at;i<at+size_t(length);++i)
                    pcm[i]=int16_t(std::clamp(pcm[i]+6000*std::sin(2*std::numbers::pi*1020*double(i)/sample_rate),-32768.0,32767.0));
                at+=size_t(length+unit);
            }
            at+=size_t(2*unit);
        }
    }
    write_audio(root/"recordings/1797660000000_USB.wav",{"lab",350000,"USB",false,2400},1797660000000LL*12,pcm);
    std::ofstream(root/"ndb.tsv")<<"# Lab\nXYZ\t350000\t50.0\t0.0\tGB\tLab Beacon\nXYZ\t390000\t40.0\t0.0\tES\tOther\n";
    Display display;
    Controller vm({.root=root,.offline=true,.no_usb=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& v=m.listen;
    const auto& b=v.beacon;
    auto check=[&](bool ok,const char* why){if (!ok) throw std::runtime_error(std::string(why)+": "+v.status+" "+m.hint+" ["+b.id.text+"]");};
    auto keys=[&](std::string_view input){ for (char c:input) vm.key(c); };
    auto until=[&](auto predicate,const char* why){
        const auto end=std::chrono::steady_clock::now()+40s;
        do { vm.tick(); lv_timer_handler(); if (predicate()) return; std::this_thread::sleep_for(10ms); }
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
    keys("7\r");
    check(m.page==Page::Listen && v.playing_file() && v.preset.tuning.dial==350000 && v.preset.tuning.demod==Demod::USB,
          "NDB recording did not open in Listen USB");
    keys("i");
    check(v.panel==ListenView::Panel::Main,"identified from too little audio");
    until([&]{return v.state==ListenView::State::Finished;},"replay did not finish");
    keys("i");
    check(v.panel==ListenView::Panel::Beacon && b.pending,"I did not start beacon ID");
    until([&]{return !b.pending;},"beacon ID did not finish");
    check(std::abs(b.id.tone_hz-1020)<=4 && b.id.ident=="XYZ" && b.id.repeats>=2,"repeated ID not found");
    check(b.matches.size()==1 && b.matches.front().beacon->name=="Lab Beacon" && !b.matches.front().km,
          "list match must share ident and frequency; no distance without a receiver location");
    shot("beacon");
    keys("\033");
    check(v.panel==ListenView::Panel::Main,"Esc did not leave beacon ID");
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
