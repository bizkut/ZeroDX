#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "core/listen_bands.hpp"
#include "core/wave.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
#include <thread>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

int main(int argc,char** argv) try {
    if (argc!=4) return 2;
    const fs::path root=argv[1],shots=argv[2];
    const std::string source=argv[3];
    Display display;
    using State=ListenView::State;
    Controller vm({.root=root,.no_usb=true,.no_directory=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& v=m.listen;
    const auto& tune=v.preset.tuning;
    auto check=[&](bool ok,const char* why){if (!ok) throw std::runtime_error(std::string(why)+": "+v.status+" "+m.hint);};
    auto keys=[&](std::string_view input){ for (char c:input) vm.key(c); };
    auto shot=[&](std::string name){
        for (bool light:{false,true}) {
            if (m.light!=light) keys("t");
            vm.tick();lv_timer_handler();lv_refr_now(nullptr);
            display.screenshot((shots/(name+(light?"-light.png":"-dark.png"))).string());
        }
    };
    auto until=[&](auto predicate) {
        auto limit=std::chrono::steady_clock::now()+5s;
        do { vm.tick(); lv_timer_handler(); if (predicate()) return; std::this_thread::sleep_for(9ms); }
        while (std::chrono::steady_clock::now()<limit);
        check(false,"Listener timeout");
    };
    auto listen=[&](double wanted,double rejected){
        until([&]{return v.state==State::Live && vm.radio.window().samples.size()>=6000;});
        auto window=vm.radio.window();
        auto energy=[&](double hz){
            std::complex<double> sum{};
            int n=0;
            for (auto sample:std::span(window.samples).last(3600))
                sum+=std::polar(1.,2*std::numbers::pi*hz*n++/sample_rate)*double(sample);
            return std::abs(sum)/3600;
        };
        check(energy(wanted)>100 && energy(wanted)>10*energy(rejected),"Wrong audio frequency or sideband");
    };
    shot("home");keys("l");vm.tick();
    check(m.page==Page::Listen && m.muted && tune.dial==6070000 && tune.demod==Demod::AM,"initial Listen");
    check(v.hint.find("Bench Radio")!=std::string::npos,"missing schedule hint");
    keys("6");check(v.selected==source,"pin");shot("setup");
    keys("d99999\r");check(v.panel==ListenView::Panel::Dial && tune.dial==6070000,"accepted invalid dial");
    keys("\033d6070000");shot("dial");keys("\r");
    keys("g6");check(v.memories[0] && v.memories[0]->tuning.dial==6070000,"memory save");keys("8");
    auto band=[&](std::string_view name){
        keys("b");auto list=listen_bands();
        for (size_t i=0;i<list.size() && list[v.row].name!=name;++i) keys("5");
        check(name==list[v.row].name,"missing band");keys("7");
    };
    band("MW 9k");keys("c");check(tune.dial==1008000,"9 kHz MW");
    band("MW 10k");keys("z");check(tune.dial==990000,"10 kHz MW");shot("mw");
    band("40m LSB");check(tune.demod==Demod::LSB,"40 m default");keys("b");shot("bands");keys("8");
    band("20m USB");check(tune.demod==Demod::USB,"20 m default");
    band("CB US/CEPT");keys("d27225000\rc");check(tune.dial==27235000,"skipped CB ch24");shot("cb");
    keys("g56");keys("8g");shot("memory");keys("7");
    check(tune.dial==6070000 && tune.cut==4000,"memory recall");
    keys("78");check(v.state==State::Setup,"pending stop");
    keys("7");listen(900,1800);keys("x-+");shot("am");
    check(v.cursor==1050 && m.volume==50 && m.muted && m.rows.empty(),"digital or playback state");
    if (source!="spy") {
        // Synchronous AM on the same AM test signal: V cycles AM, USB, LSB, SAM.
        keys("8");check(v.state==State::Setup,"stop");
        keys("vvv");check(tune.demod==Demod::SAM && tune.cut==4000,"V did not reach SAM");
        keys("7");until([&]{return v.state==State::Live && v.carrier;});
        listen(900,1800);shot("sam");
        // SAM-U on the same AM signal: the 900 Hz tone is on both sides.
        keys("8");check(v.state==State::Setup,"stop");
        keys("v");check(tune.demod==Demod::SAMU && tune.cut==4000,"V did not reach SAM-U");
        keys("7");until([&]{return v.state==State::Live && v.carrier;});
        listen(900,1800);shot("sam-u");
        keys("88");check(m.page==Page::Home,"stop");return 0;
    }
    keys("r");until([&]{return m.hint.starts_with("Saved ");});
    keys("v");listen(1000,1700);shot("usb");
    keys("vw");listen(1700,1000);check(tune.cut==3000,"bandwidth");shot("lsb");
    keys("65");check(tune.dial==6070010 && vm.radio.window().samples.empty(),"fine tuning retained old PCM");
    listen(1700,1000);keys("[0");shot("fine");keys("88");
    check(m.page==Page::Home && m.controls.mode==Mode::FT8 && m.controls.dial==0 && !m.search.active(),"digital mode isolation");
    keys("7");check(m.files.size()==1,"missing WAV");
    Wave saved(m.files.front().host);
    check(saved.capture.frequency==6070000 && saved.capture.mode=="AM" && saved.capture.audio_cut==4000 && saved.start,"AM metadata");
    keys("\r");check(v.state==State::Replay && tune.demod==Demod::AM,"WAV sent to digital decoder");
    until([&]{return v.state==State::Finished;});shot("wav");
    check(vm.radio.window().samples.size()==size_t(saved.frames()),"replay length");
    keys("8");check(m.page==Page::Files && tune.dial==6070010,"lost previous manual dial");
    const auto wav=fs::path(m.files.front().host);
    shot("files");keys("6");shot("delete");check(m.confirm_delete && fs::exists(wav),"6 Delete removed a file without confirmation");
    keys("\033");check(m.page==Page::Files && !m.confirm_delete && fs::exists(wav),"Esc did not cancel deletion");
    keys("\b8");check(m.page==Page::Files && fs::exists(wav),"8 Cancel deleted the file or left Files");
    keys("\b7");check(m.page==Page::Files && !fs::exists(wav) && m.files.empty() && !m.confirm_delete,"7 Delete failed");
    keys("\b");check(!m.confirm_delete,"empty list offered deletion");
    shot("deleted");
    check(!read_log(root/"radio.db",{}).total,"analog data reached digital log");
    return 0;
} catch (const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
