// Live NFM and broadcast FM in Listen through a local rtl_tcp receiver.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "core/listen_bands.hpp"
#include "fake_rtl_tcp.hpp"
#include "fm_signal.hpp"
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
    // Marine channel 16 with a 1 kHz tone at 3 kHz deviation; a broadcast
    // station with RDS (PS ZERODXFM) at 98.0 MHz, looped.
    constexpr int wide=960000;
    const auto broadcast=fm_signal::broadcast(wide,6);
    FakeRtlTcp* dongle=nullptr;
    FakeRtlTcp rtl({},[&](uint64_t n,uint32_t center)->std::complex<double> {
        const double t=double(n)/dongle->pace;
        if (std::abs(98000000.0-center)<=300000) {
            // As on a real dongle, a station on the center is not usable.
            const double offset=98000000.0-center;
            if (dongle->pace!=wide || std::abs(offset)<110000) return {};
            const auto x=broadcast[n%broadcast.size()];
            return std::complex<double>(x.real(),x.imag())*std::polar(1.0,2*std::numbers::pi*offset*t);
        }
        const double offset=156800000.0-center;
        if (std::abs(offset)>100000) return {};
        return std::polar(0.3,2*std::numbers::pi*offset*t+3*std::sin(2*std::numbers::pi*1000*t));
    });
    dongle=&rtl;
    rtl.follow=true;
    std::ofstream(root/"receivers.json")<<R"([{"source":"rtl_tcp","name":"Local RTL","host":"127.0.0.1","port":)"
        <<rtl.port<<R"(,"low":24000000,"high":1766000000,"rate":240000},
        {"source":"kiwi","name":"Kiwi","host":"kiwi.local","low":0,"high":30000000}])";
    Display display;
    Controller vm({.root=root,.no_usb=true,.no_directory=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& v=m.listen;
    const auto& tune=v.preset.tuning;
    auto check=[&](bool ok,const char* why){if (!ok) throw std::runtime_error(std::string(why)+": "+v.status+" "+m.hint);};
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
    keys("d1000000000\r"); check(tune.dial==1000000000 && tune.demod==Demod::NFM,"1 GHz dial entry");
    keys("d156800000\r");
    const auto& marine=listen_bands()[size_t(v.preset.band)];
    check(std::string_view(marine.name)=="Marine VHF" && tune.demod==Demod::NFM && tune.cut==16000,
          "dial entry did not select Marine VHF NFM");
    check(channel_name(marine,tune.dial)=="CH 16","channel 16 name");
    keys("v"); check(tune.demod==Demod::NFM && m.hint.find("NFM only")!=std::string::npos,"V offered a mode NFM cannot change to");
    auto req=m.controls; req.locked.clear();
    const auto sources=listen_receivers(req,m.receivers,tune);
    check(sources.size()==1 && sources.front().source==Source::RtlTcp,"Kiwi offered for FM");
    auto kiwi=[&](Tuning t){
        return std::ranges::any_of(listen_receivers(req,m.receivers,t),[](const Receiver& r){return r.source==Source::Kiwi;});
    };
    check(kiwi({Demod::AM,29600000,4000}) && !kiwi({Demod::NFM,29600000,16000}),"Kiwi excluded from 10 m AM or kept for 10 m FM");
    shot("nfm-setup");
    keys("\r");
    until([&]{return v.state==ListenView::State::Live && v.carrier;},"NFM squelch did not open on channel 16");
    check(m.hint.empty(),"error while listening to NFM");
    shot("nfm");
    keys("l"); check(!v.squelch && m.hint=="Squelch off","L did not turn squelch off");
    keys("l"); check(v.squelch,"L did not turn squelch back on");
    keys("c"); check(tune.dial==156825000 && channel_name(marine,tune.dial)=="CH 76","C did not step to the next channel");
    until([&]{return v.state==ListenView::State::Live && !v.carrier;},"squelch stayed open on an empty channel");
    keys("k");
    keys("d98000000\r");
    check(std::string_view(listen_bands()[size_t(v.preset.band)].name)=="FM bcast" && tune.demod==Demod::WFM &&
          tune.cut==200000,"dial entry did not select broadcast WFM");
    keys("\r");
    until([&]{return v.rds.find("PS:ZERODXFM")!=std::string::npos;},"RDS station name not shown");
    check(v.rds.starts_with("PI:6A42") && m.hint.empty(),"RDS PI or an error while listening");
    shot("wfm");
    keys("k");
    keys("v"); check(tune.demod==Demod::NFM && tune.cut==16000,"V did not switch broadcast WFM to NFM");
    keys("v"); check(tune.demod==Demod::WFM,"V did not cycle back to WFM");
    // Memories keep FM modes.
    keys("g"); keys("r"); keys("\033");
    keys("d7100000\r"); check(tune.demod!=Demod::WFM,"HF kept WFM");
    keys("g\r"); check(tune.demod==Demod::WFM && tune.dial==98000000,"memory did not restore WFM");
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
