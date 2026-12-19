// AM scanner through Listen: a local rtl_tcp server places AM carriers at
// fixed RF frequencies relative to each tuning request, with a DC spike.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "core/listen_bands.hpp"
#include "fake_rtl_tcp.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <thread>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

namespace {
// RF Hz -> carrier amplitude (noise sigma 0.04 per component, full scale 1).
const std::map<int64_t,double> stations{{3905000,0.30},{3950000,0.10},{3985000,0.02}};
}

int main(int argc,char** argv) try {
    if (argc!=2) return 2;
    const fs::path out=argv[1], root=out/"root";
    fs::remove_all(root);
    fs::create_directories(root);
    FakeRtlTcp server(stations);
    std::ofstream(root/"receivers.json")<<R"([{"source":"rtl_tcp","name":"Bench RTL","host":"127.0.0.1","port":)"
        <<server.port<<R"(,"low":100000,"high":30000000,"rate":240000,"hf_verified":true}])";
    std::ofstream(root/"schedules.json")<<R"({"schema":1,"catalogs":[{"source":"Lab","version":"1","updated":"2026-01-01","rows":[)"
        R"({"hz":3950000,"station":"Bench AM","service":"Broadcast","weekdays":[1,2,3,4,5,6,7],"start":"00:00","end":"24:00","from":"2000-01-01","until":"2100-01-01"}]}]})";
    Display display;
    Controller vm({.root=root,.no_usb=true,.no_directory=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& v=m.listen;
    const auto& s=v.scan;
    auto check=[&](bool ok,const char* why){if (!ok) throw std::runtime_error(std::string(why)+": "+s.status+" "+v.status+" "+m.hint);};
    auto keys=[&](std::string_view input){ for (char c:input) vm.key(c); };
    auto until=[&](auto predicate,const char* why){
        const auto end=std::chrono::steady_clock::now()+15s;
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
    check(m.page==Page::Listen,"Listen did not open");
    // An SSB bank offers no scan.
    keys("b"); const auto bands=listen_bands();
    auto pick=[&](std::string_view name){
        for (size_t i=0;i<bands.size() && bands[v.row].name!=name;++i) keys("5");
        check(bands[v.row].name==name,"missing band");
    };
    pick("40m LSB"); keys("n");
    check(v.panel==ListenView::Panel::Bands && !s.active(),"scan started on an SSB bank");
    pick("SW 75m"); shot("scan-bands"); keys("6");
    check(v.panel==ListenView::Panel::Scan && s.active(),"6 Scan did not start");
    const auto started=std::chrono::steady_clock::now();
    until([&]{return s.running;},"scan did not connect");
    shot("scan-running");
    until([&]{return !s.active();},"scan did not finish");
    const auto seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
    std::cout<<"SW 75m: "<<s.total<<" channels, "<<server.connections<<" connection(s), "<<seconds<<" s\n";
    check(s.status=="Finished" && s.done==s.total && s.total==21,"incomplete scan");
    check(s.hits.size()==stations.size(),"wrong number of stations");
    for (size_t i=0;i<s.hits.size();++i)
        check(stations.contains(s.hits[i].hz),"reported a channel without a carrier");
    check(s.hits[0].db>s.hits[1].db && s.hits[1].db>s.hits[2].db,"levels do not follow carrier strength");
    check(s.hits[1].station=="Bench AM" && s.hits[0].station.empty(),"schedule hint not attached to its carrier only");
    keys("5"); shot("scan-found");
    // Listen to the second station, then step to the next found one.
    keys("7");
    check(v.panel==ListenView::Panel::Main && v.preset.tuning.dial==3950000 && v.preset.tuning.demod==Demod::AM,"Listen did not tune the hit");
    until([&]{return v.state==ListenView::State::Live;},"no audio from the found station");
    shot("scan-listen");
    keys("6"); check(v.preset.tuning.dial==3985000,"6 Next did not step to the next station");
    keys("6"); check(v.preset.tuning.dial==3905000,"Next did not wrap");
    keys("8"); check(v.state==ListenView::State::Setup,"stop");
    // N reopens the retained results; Rescan and Stop work; Esc returns.
    keys("n"); check(v.panel==ListenView::Panel::Scan && !s.active() && s.hits.size()==3,"results not retained");
    keys("6"); check(s.active() && s.hits.empty(),"Rescan did not restart");
    keys("8"); check(!s.active() && s.status=="Stopped","Stop did not stop the scan");
    keys("\033"); check(v.panel==ListenView::Panel::Main,"Esc did not leave results");
    keys("\033"); check(m.page==Page::Home,"Esc did not leave Listen");
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
