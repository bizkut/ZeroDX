// Listen scanners through a local rtl_tcp receiver at 2.4 MS/s: FM broadcast
// stations named from RDS, and channel activity on PMR446.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "fake_rtl_tcp.hpp"
#include "fm_signal.hpp"
#include "core/listen_bands.hpp"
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
    constexpr int rate=2400000;
    // Two broadcast stations with RDS (PS ZERODXFM), and on PMR446 channel 3
    // one 4 s NFM transmission (1 kHz tone, 2.5 kHz deviation) starting with
    // the first PMR446 connection.
    const auto broadcast=fm_signal::broadcast(rate,6);
    const double pmr3=446031250, pmr5=446056250;
    std::atomic<int64_t> burst_start{0};
    // Constant interference on PMR446 channel 5: 40 tones within +/-3 kHz,
    // noise to the FM discriminator, so the squelch stays closed.
    std::vector<std::complex<float>> hum(rate);
    {
        std::mt19937 rng(7);
        std::uniform_real_distribution<double> hz(-3000,3000), phase(0,2*std::numbers::pi);
        for (int k=0;k<40;++k) {
            const double f=std::round(hz(rng)), p=phase(rng);
            for (int i=0;i<rate;++i) hum[size_t(i)]+=std::polar(0.02f,float(2*std::numbers::pi*f*i/rate+p));
        }
    }
    FakeRtlTcp rtl({},[&](uint64_t n,uint32_t center)->std::complex<double> {
        const double t=double(n)/rate;
        std::complex<double> v;
        for (double station:{89100000.0,99500000.0}) {
            const double offset=station-center;
            if (std::abs(offset)>1100000) continue;
            const auto x=broadcast[n%broadcast.size()];
            v+=std::complex<double>(x.real(),x.imag())*std::polar(1.0,2*std::numbers::pi*offset*t);
        }
        const double offset=pmr3-center;
        if (std::abs(offset)<1100000) {
            const auto now=std::chrono::steady_clock::now().time_since_epoch().count();
            int64_t expected=0;
            burst_start.compare_exchange_strong(expected,now);
            if (now-burst_start.load()<std::chrono::nanoseconds(4s).count())
                v+=std::polar(0.3,2*std::numbers::pi*offset*t+2.5*std::sin(2*std::numbers::pi*1000*t));
            const auto h=hum[n%hum.size()];
            v+=std::complex<double>(h.real(),h.imag())*std::polar(1.0,2*std::numbers::pi*(pmr5-center)*t);
        }
        return v;
    });
    rtl.pace=rate;
    std::ofstream(root/"receivers.json")<<R"([{"source":"rtl_tcp","name":"Local RTL","host":"127.0.0.1","port":)"
        <<rtl.port<<R"(,"low":24000000,"high":1766000000,"rate":2400000}])";
    Display display;
    Controller vm({.root=root,.no_usb=true,.no_directory=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& v=m.listen;
    const auto& s=v.scan;
    auto check=[&](bool ok,const char* why){if (!ok) throw std::runtime_error(std::string(why)+": "+s.status+" "+v.status+" "+m.hint);};
    auto keys=[&](std::string_view input){ for (char c:input) vm.key(c); };
    auto until=[&](auto predicate,const char* why,std::chrono::seconds limit){
        const auto end=std::chrono::steady_clock::now()+limit;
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
    // FM broadcast: N scans the bank, then reads each station's RDS name.
    keys("d98000000\r");
    check(std::string_view(listen_bands()[size_t(v.preset.band)].name)=="FM bcast","dial did not select FM bcast");
    keys("n");
    check(v.panel==ListenView::Panel::Scan && s.pending,"N did not start the FM scan");
    until([&]{return s.running;},"FM sweep did not start",10s);
    until([&]{return s.naming>=0;},"FM sweep did not finish",60s);
    check(s.hits.size()==2 && s.hits[0].hz==89100000 && s.hits[1].hz==99500000,"FM stations not found exactly once each");
    shot("fm-naming");
    until([&]{return !s.active();},"RDS naming did not finish",40s);
    check(s.hits[0].station=="ZERODXFM" && s.hits[1].station=="ZERODXFM" && s.status=="Finished","RDS names missing");
    shot("fm-stations");
    // Enter listens to the selected station in WFM.
    keys("\r");
    check(v.panel==ListenView::Panel::Main && v.preset.tuning.demod==Demod::WFM && v.preset.tuning.dial==89100000,
          "Enter did not tune the station in WFM");
    keys("k");
    // PMR446 activity: the transmission is logged and held until the
    // squelch has been closed for 3 s, then sweeping resumes.
    keys("d446006250\r");
    check(std::string_view(listen_bands()[size_t(v.preset.band)].name)=="PMR446","dial did not select PMR446");
    keys("n");
    until([&]{return s.holding>=0;},"activity not detected",20s);
    check(s.hits.size()==2 && s.hits[size_t(s.holding)].hz==446031250 && s.hits[size_t(s.holding)].count>=1,
          "the transmission was not the channel held first");
    until([&]{return v.state==ListenView::State::Live && v.carrier;},"squelch did not open on the held channel",15s);
    shot("activity-hold");
    until([&]{return s.holding<0 && s.running && s.sweeps>=2;},"sweep did not resume after the transmission",20s);
    check(s.hits[0].misses==0,"a transmission counted as a miss");
    // The interference is held without speech twice, then locked out: still
    // logged, no longer stopping the scan.
    until([&]{return s.hits[1].locked_out();},"interference not locked out",40s);
    const int sweeps=s.sweeps;
    until([&]{return s.sweeps>=sweeps+2;},"sweeps stopped after the lockout",20s);
    check(s.holding<0 && s.hits[1].hz==446056250 && s.hits[1].count>s.hits[0].count,"locked-out channel held or not logged");
    shot("activity-sweep");
    keys("k");
    check(!s.active() && s.status=="Stopped","K did not stop the activity scan");
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
