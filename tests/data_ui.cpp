// Data modes from Home: the mode list, live APRS through a local rtl_tcp
// receiver, and an RTTY recording replayed through the same decode page.
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "core/recording.hpp"
#include "fake_rtl_tcp.hpp"
#include "acars_signal.hpp"
#include "aprs_signal.hpp"
#include <fstream>
#include <iostream>
#include <map>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

namespace {
// Continuous-phase RTTY, 45.45 baud, mark 2125 Hz, space 170 Hz below
// (amateur convention, the Radio Lab default), ITA2 with 1.5 stop bits.
std::vector<int16_t> rtty(std::string_view text) {
    static const std::map<char,unsigned> letters{
        {'A',0x03},{'B',0x19},{'C',0x0E},{'D',0x09},{'E',0x01},{'F',0x0D},{'G',0x1A},{'H',0x14},{'I',0x06},
        {'J',0x0B},{'K',0x0F},{'L',0x12},{'M',0x1C},{'N',0x0C},{'O',0x18},{'P',0x16},{'Q',0x17},{'R',0x0A},
        {'S',0x05},{'T',0x10},{'U',0x07},{'V',0x1E},{'W',0x13},{'X',0x1D},{'Y',0x15},{'Z',0x11},{' ',0x04}};
    static const std::map<char,unsigned> figures{{'1',0x17},{'2',0x13},{'3',0x01},{'4',0x0A},{'5',0x10},
        {'6',0x15},{'7',0x07},{'8',0x06},{'9',0x18},{'0',0x16}};
    std::vector<int16_t> pcm;
    double phase=0, half_bits=0;
    const double half=12000/45.45/2;
    auto tone=[&](bool mark,double halves){
        half_bits+=halves;
        while (pcm.size()<size_t(half_bits*half)) {
            phase+=2*std::numbers::pi*(mark?2125:1955)/12000.0;
            pcm.push_back(int16_t(std::lround(6000*std::sin(phase))));
        }
    };
    auto frame=[&](unsigned code){
        tone(false,2);
        for (unsigned bit=1;bit<32;bit<<=1) tone(code&bit,2);
        tone(true,3);
    };
    tone(true,60);
    bool figs=false;
    for (int repeat=0;repeat<3;++repeat) {
        frame(0x1F); figs=false; // LTRS
        for (char c:text) {
            if (auto f=figures.find(c);f!=figures.end()) { if (!figs) { frame(0x1B); figs=true; } frame(f->second); }
            else { if (figs) { frame(0x1F); figs=false; } frame(letters.at(c)); }
        }
        frame(0x08); frame(0x02); // CR LF
    }
    tone(true,60);
    return pcm;
}
// A short IOC 576 / 120 LPM chart: 2 s APT start (300 Hz), 8 phasing lines,
// 10 picture lines (gray 64 then 192 after a white margin), 2 s APT stop.
std::vector<int16_t> fax() {
    std::vector<int16_t> pcm;
    double phase=0;
    auto gray=[&](int level){
        phase+=2*std::numbers::pi*(1500+800.0*level/255)/12000;
        pcm.push_back(int16_t(std::lround(9000*std::sin(phase))));
    };
    for (int i=0;i<24000;++i) gray(i/20%2?255:0);
    for (int i=0;i<8*6000;++i) gray(i%6000<300?255:0);
    for (int i=0;i<10*6000;++i) { const int x=i%6000; gray(x<300?255:x<3000?64:192); }
    for (int i=0;i<24000;++i) gray(i*3/40%2?255:0);
    for (int i=0;i<12000;++i) gray(0);
    return pcm;
}
}

int main(int argc,char** argv) try {
    if (argc!=2) return 2;
    const fs::path out=argv[1], root=out/"root";
    fs::remove_all(root);
    fs::create_directories(root/"recordings");
    using namespace aprs_signal;
    const auto aprs=fm_iq(frame(ui("!4730.00N/12230.00W>ZeroDX APRS bench")),FakeRtlTcp::rate,3000);
    FakeRtlTcp rtl({},[&](uint64_t n,uint32_t center)->std::complex<double> {
        if (std::abs(144390000.0-center)>=100000) return {};
        const size_t i=n%size_t(3*FakeRtlTcp::rate);
        if (i>=aprs.size()) return {};
        const double t=double(n)/FakeRtlTcp::rate;
        return std::complex<double>(aprs[i].real(),aprs[i].imag())*std::polar(1.0,2*std::numbers::pi*(144390000.0-center)*t);
    });
    std::ofstream(root/"receivers.json")<<R"([{"source":"rtl_tcp","name":"Local RTL","host":"127.0.0.1","port":)"
        <<rtl.port<<R"(,"low":24000000,"high":1766000000,"rate":240000}])";
    write_audio(root/"recordings/1797660000000_RTTY.wav",{"lab",14080000,"RTTY",false,0},1797660000000LL*12,
                rtty("CQ CQ DE DL1ABC DL1ABC K"));
    Display display;
    Controller vm({.root=root,.no_usb=true,.no_directory=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& s=m.search;
    auto check=[&](bool ok,const char* why){if (!ok) throw std::runtime_error(std::string(why)+": "+s.note+" "+m.hint);};
    auto keys=[&](std::string_view input){ for (char c:input) vm.key(c); };
    auto until=[&](auto predicate,const char* why,std::chrono::seconds limit=20s){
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
    // FT8 on a dongle without an HF path, chosen with 20 m set: it starts on
    // the bands the tuner reaches instead of refusing.
    keys("b"); check(m.controls.mode==Mode::FT8 && m.controls.dial==14074000,"first FT8 band is not 14.074 MHz");
    vm.open(Page::Receivers); vm.tick();
    check(m.receivers.size()==1,"dongle not listed");
    keys("\r");
    check(s.active() && s.current() && s.current()->dial==24915000 && m.hint.find("24 MHz")!=std::string::npos,"FT8 did not start on the dongle");
    until([&]{return rtl.last_center==24915000+60000;},"dongle not tuned for FT8");
    keys("k"); vm.model.controls.locked.clear(); vm.open(Page::Home);
    // ACARS from a recording: Enter opens the message with labeled fields.
    {
        using namespace acars_signal;
        const auto file=root/"recordings/1797788000000_ACARS.wav";
        Pcm pcm(12000,0);
        for (auto [body,head]:{std::pair{"M01AMH0389","2.9M-MTI\x15Q01"},
                               std::pair{"M02AMH01733C01 POSWX 0173/24 VIDP/WMKK .9M-MVL\r\n/POS N003.675E101.535/UTC 130100/FL 210/ETA 1345",
                                         "2.9M-MVL\x15" "802"}}) {
            const auto burst=modulate(frame(body,head),{.tail=6000});
            pcm.insert(pcm.end(),burst.begin(),burst.end());
        }
        write_audio(file,{"lab",131550000,"ACARS",false,0},1797788000000LL*12,pcm);
        keys("p");
        const auto at=std::ranges::find_if(m.files,[](const Receiver& r){return r.name.ends_with("_ACARS.wav");});
        check(at!=m.files.end(),"ACARS recording not listed");
        vm.model.selected=int(at-m.files.begin());
        keys("\r");
        until([&]{return m.rows.size()==2;},"ACARS recording did not decode");
        if (m.page!=Page::Decode) keys(" ");
        shot("acars");
        keys("\r"); check(m.page==Page::Detail,"Enter did not open the message");
        auto field=[&](std::string_view label){
            for (auto& f:m.rows[size_t(m.selected)].fields) if (f.label==label) return f.value;
            return std::string{};
        };
        check(field("From")=="VIDP" && field("To")=="WMKK" && field("Position")=="3.675 N, 101.535 E","ACARS contents not labeled");
        shot("acars-detail");
        for (int i=0;i<40;++i) { keys("x"); vm.tick(); lv_timer_handler(); lv_refr_now(nullptr); }
        const int end=m.detail_row;
        check(end>0 && end<20,"scroll did not stop at the end of the message");
        shot("acars-detail-end");
        keys("f"); check(m.detail_row==end-1,"Up did not scroll back");
        keys("c"); check(m.selected==1 && m.detail_row==0 && field("Type")=="Link test (Q0)","Older did not open the previous message");
        shot("acars-link-test");
        keys("z"); check(m.selected==0,"Newer did not return");
        keys("\033"); check(m.page==Page::Decode,"Esc did not return to the list");
        keys("k");
        fs::remove(file);
    }
    // 4 Mode opens the list; pick APRS.
    keys("v"); check(m.page==Page::Modes,"Mode did not open the mode list");
    const int aprs_row=int(std::ranges::find(mode_order,Mode::APRS)-std::begin(mode_order));
    for (int i=0;i<40 && m.mode_row!=aprs_row;++i) keys("x");
    check(m.mode_row==aprs_row,"X did not move through the mode list");
    shot("modes");
    keys("\r"); check(m.page==Page::Home && m.controls.mode==Mode::APRS,"Use did not select APRS");
    keys("b"); check(m.controls.dial==144390000,"first APRS band is not 144.390 MHz");
    shot("home-aprs");
    keys("\r");
    until([&]{return s.status==Status::Confirmed;},"APRS report did not confirm the receiver");
    check(!m.rows.empty() && m.rows.front().text.find("@ 47.5000, -122.5000 N0CALL-12")!=std::string::npos,
          "APRS row lacks the reported position");
    if (m.page!=Page::Decode) keys(" ");
    shot("aprs");
    keys("k");
    // An RTTY recording from Files replays through the RTTY decoder.
    keys("p"); check(m.page==Page::Files,"Files");
    keys("\r");
    check(m.controls.mode==Mode::RTTY || s.request.mode==Mode::RTTY,"recording did not select RTTY");
    until([&]{return !m.rows.empty() && std::ranges::any_of(m.rows,[](const Message& r){return r.text.find("DE DL1ABC")!=std::string::npos;});},
          "RTTY text not decoded from the recording");
    if (m.page!=Page::Decode) keys(" ");
    shot("rtty");
    // A on the waterfall opens the mode list; choosing PSK31 replays the same
    // recording in that mode, and Esc from the list returns to the waterfall.
    keys(" "); check(m.page==Page::Radio,"Space did not return to the waterfall");
    keys("a"); check(m.page==Page::Modes && mode_order[size_t(m.mode_row)]==Mode::RTTY,"A did not open the mode list at RTTY");
    keys("\033"); check(m.page==Page::Radio && s.request.mode==Mode::RTTY,"Esc did not return to the waterfall unchanged");
    keys("ax\r");
    check(m.page==Page::Radio && s.request.mode==Mode::PSK31 && s.current() &&
          s.current()->receiver.source==Source::Replay && s.current()->receiver.host.ends_with("_RTTY.wav"),
          "mode switch did not replay the same recording as PSK31");
    // V ID on the RTTY signal while the PSK31 decoder runs: it names RTTY
    // with the mark it measured; Switch replays in RTTY at that tone.
    until([&]{return s.status==Status::Finished;},"PSK31 replay of the RTTY recording did not finish",40s);
    keys("xxxxxxxxxxx"); check(m.cursor==2050,"X did not move the cursor to 2050 Hz");
    // W (narrow filter) makes the steps 10 Hz; off again, 50 Hz.
    keys("w"); check(m.narrow,"W did not narrow the filter");
    keys("xx"); check(m.cursor==2070,"narrow filter did not give 10 Hz cursor steps");
    shot("cursor-narrow");
    keys("ff"); keys("w"); check(!m.narrow && m.cursor==2050,"W did not restore the wide filter");
    keys("x"); check(m.cursor==2100,"wide filter did not give 50 Hz cursor steps");
    keys("f");
    keys("v"); check(m.page==Page::Signal,"V did not open Signal ID");
    until([&]{return !m.probe.pending;},"Signal ID did not finish",60s);
    check(m.probe.result.mode==Mode::RTTY && std::abs(m.probe.result.tone_hz-2125)<=6 && !m.probe.result.reverse,
          ("V ID did not name RTTY at 2125 Hz: "+m.probe.result.reason).c_str());
    check(m.can_switch_signal(),"Switch not offered for RTTY");
    shot("signal-rtty");
    keys("\r");
    check(s.request.mode==Mode::RTTY && s.current() && s.current()->data_tone==m.probe.result.tone_hz,
          "Switch did not replay in RTTY at the measured tone");
    until([&]{return std::ranges::any_of(m.rows,[](const Message& r){return r.text.find("DE DL1ABC")!=std::string::npos;});},
          "RTTY at the measured tone did not decode");
    // A to WeatherFax drops the RTTY tone (fax has none) and still starts.
    const int fax_row=int(std::ranges::find(mode_order,Mode::Fax)-std::begin(mode_order));
    keys("a");
    for (int i=0;i<40 && m.mode_row!=fax_row;++i) keys("x");
    keys("\r");
    check(s.request.mode==Mode::Fax && s.current() && s.current()->data_tone==0 && s.status!=Status::Failed,
          "switch to WeatherFax kept the RTTY tone or failed");
    until([&]{return s.status==Status::Finished || s.status==Status::Failed;},"WeatherFax replay did not end",40s);
    check(s.status==Status::Finished,"WeatherFax replay failed after the RTTY tone");
    // A still opens the mode list once the session has ended.
    const auto shown=m.page;
    keys("a"); check(m.page==Page::Modes,"A after a finished session did not open the mode list");
    keys("\033"); check(m.page==shown,"Esc did not return to the page A came from");
    keys("k");
    // A WeatherFax recording: the picture shows on the decode page while it
    // arrives and the finished chart is saved to images/.
    write_audio(root/"recordings/1797660100000_WeatherFax.wav",{"lab",7878100,"WeatherFax",false,0},1797660100000LL*12,fax());
    keys("p"); check(m.page==Page::Files && m.files.front().name.ends_with("WeatherFax.wav"),"fax recording not listed first");
    keys("\r");
    check(m.controls.mode==Mode::Fax || s.request.mode==Mode::Fax,"recording did not select WeatherFax");
    until([&]{return m.preview != nullptr;},"no fax picture while receiving");
    if (m.page!=Page::Decode) keys(" ");
    shot("fax");
    auto saved=[&]{
        std::error_code error;
        for (const auto& f:fs::directory_iterator(root/"images",error)) if (f.path().extension()==".png") return true;
        return false;
    };
    until(saved,"finished chart not saved to images/",40s);
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
