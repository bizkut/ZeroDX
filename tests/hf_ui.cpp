#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include "core/wave.hpp"
#include <png.h>
#include <chrono>
#include <algorithm>
#include <cstdlib>
#include <unistd.h>
#include <iostream>
#include <thread>
#include <stdexcept>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace {
void check(bool condition,const char* message) { if (!condition) throw std::runtime_error(message); }
struct State {
    fs::path root;
    explicit State(const fs::path& base) {
        fs::create_directories(base);
        auto name=(base/"run-XXXXXX").string();
        check(mkdtemp(name.data()),"temporary replay state");
        root=name;
        fs::create_directory(root/"recordings");
    }
    ~State() { std::error_code ignored; fs::remove_all(root,ignored); }
};
}
int main(int argc,char** argv) try {
    if (argc!=5) return 2;
    const fs::path shots=argv[1], input=argv[2];
    State state(shots);
    const auto files=state.root/"recordings";
    fs::copy_file(input/"rtty.wav",files/"3-rtty.wav");
    fs::copy_file(input/"chart.wav",files/"2-chart.wav");
    fs::copy_file(input/"cut.wav",files/"1-cut.wav");
    Wave wave(input/"beacon.wav");
    std::vector<int16_t> samples;
    wave.blocks([&](auto,auto pcm,auto) { samples.insert(samples.end(),pcm.begin(),pcm.end()); return true; });
    write_audio(files/"0-signal.wav",{"Remote antenna",14099300,"CW",true},1767225600LL*sample_rate,samples);
    Display display;
    Controller vm({.root=state.root,.offline=true,.no_usb=true});
    Screen screen(vm);
    const auto& m=vm.model;
    const auto& lab=m.lab;
    auto keys=[&](std::string_view input){ for (char key:input) vm.key(key); };
    auto until=[&](auto predicate){
        const auto limit=std::chrono::steady_clock::now()+4s;
        do {
            vm.tick(); lv_timer_handler();
            if (predicate()) return;
            std::this_thread::sleep_for(4ms);
        } while (std::chrono::steady_clock::now()<limit);
        throw std::runtime_error("HF lab timeout: "+m.hint+" "+lab.output.status);
    };
    auto done=[&]{ until([&]{ return lab.output.finished; }); };
    auto shot=[&](std::string name){
        vm.tick();lv_timer_handler();lv_refr_now(nullptr);
        display.screenshot((shots/(name+(m.light?"-light.png":"-dark.png"))).string());
    };
    for (bool light : {false,true}) {
        if (m.light!=light) keys("t");
        keys("7");shot("files");keys("7");shot("setup");
        keys("5667");shot("edit");keys("8\r");
        check(m.hint=="Tone outside audio range","invalid input was silently accepted");
        check(lab.edit==Lab::Edit::Tone && !lab.input.config.tone,"out-of-range tone changed the decoder");
        keys("\03352125\r66bba");
        check(lab.input.config.us_tty && lab.input.config.tone==2125,"RTTY alphabet/tone");
        keys("a7");done();
        check(lab.output.text=="CQ RTTY 599\n","wrong RTTY output after resampling");
        shot("rtty");
        keys("8857444447");
        until([&]{return lab.output.preview && !lab.output.frame;});
        check(lab.output.preview->rows<96,"missing chart progress");
        shot("progress");keys("8");
        check(!lab.viewing && !lab.output.preview,"canceled job retained pixels");
        keys("7");done();
        check(lab.output.frame && lab.output.frame->complete && lab.output.frame->rows==96,"lost fax after cancel");
        shot("chart");keys("4");until([&]{return m.hint.starts_with("Saved ");});
        auto file=state.root/"images"/m.hint.substr(6);
        png_image image{}; image.version=PNG_IMAGE_VERSION;
        check(png_image_begin_read_from_file(&image,file.c_str()) && image.width==1810 && image.height==96,"saved screen thumbnail instead of full chart");
        image.format=PNG_FORMAT_RGB;
        std::vector<uint8_t> pixels(PNG_IMAGE_SIZE(image));
        check(png_image_finish_read(&image,nullptr,pixels.data(),0,nullptr) && pixels==lab.output.frame->rgb,"export changed recovered pixels");
        png_image_free(&image);
        keys("8857444447");done();
        check(lab.output.frame && !lab.output.frame->complete && lab.output.frame->rows==16,"truncated chart was not partial");
        shot("partial");
        keys("88574444447");done();
        check(lab.output.text.find("4U1UN (schedule only)")!=std::string::npos && lab.output.metadata.estimated &&
              lab.output.metadata.source=="Remote antenna","lost file timing or beacon provenance");
        shot("beacon");
        keys("888");
        check(m.page==Page::Home && !m.search.active() && !m.refreshing,"lab launched reception");
    }
    for (auto& f:fs::directory_iterator(argv[3]))
        fs::copy_file(f.path(),files/f.path().filename());
    auto open=[&](std::string_view name,hf::Kind kind) {
        keys("7");
        auto it=std::ranges::find(m.files,name,&Receiver::name);
        check(it!=m.files.end(),"missing supported replay file");
        for (int i=0; i<it-m.files.begin(); ++i) keys("5");
        keys("7");
        for (size_t i=0; i<hf::profiles.size() && lab.input.config.kind!=kind; ++i)
            keys(hf::uses_iq(lab.input.config.kind) ? "6" : "4");
        check(m.page==Page::Lab && lab.input.path.filename()==name && lab.input.config.kind==kind,"mode/file selection");
    };
    for (bool light : {false,true}) {
        if (m.light!=light) keys("t");
        open("navtex.wav",hf::Kind::Navtex); keys("d516300\ru0\r7");done();
        check(lab.output.text.find("ZCZC IA42")!=std::string::npos && lab.output.metadata.hint.find("slot A")!=std::string::npos &&
              lab.output.fixes.empty(),"scheduled hint replaced actual NAVTEX identity");
        shot("navtex"); keys("888");
        open("dsc.wav",hf::Kind::Dsc);keys("7");done();shot("dsc");
        check(lab.output.fixes.size()==1 && lab.output.fixes[0].lon==-122.5,"valid DSC position");
        keys("7");check(lab.map,"missing DSC map");shot("dsc-map");keys("8888");
        open("dsc-cut.wav",hf::Kind::Dsc);keys("7");done();keys("g");
        check(!lab.map && lab.output.fixes.empty() && !lab.output.reports,"truncation kept old position");
        shot("dsc-rejected");keys("888");
        open("selcal.wav",hf::Kind::Selcal);keys("7");done();shot("selcal");
        check(lab.output.text.find("AC-BD")!=std::string::npos && lab.output.fixes.empty(),"SELCAL identity or map");
        keys("888");
        open("voice.wav",hf::Kind::Volmet);keys("d5505000\ru1797552000000\r7");done();shot("volmet");
        keys("5");
        check(lab.volume==45 && m.volume==50 && lab.muted && lab.output.status.find("3000 samples")!=std::string::npos &&
              !lab.output.reports,"VOLMET leaked audio state or invented a report");
        keys("888");
        open("good.jsonl",hf::Kind::Hfdl);keys("4");done();shot("hfdl");
        check(lab.output.fixes.size()==2 && lab.output.reports==2,"HFDL acceptance/dedup");
        keys("74");check(lab.map && lab.fix==0,"map browsing");shot("hfdl-map");keys("8888");
        open("broken.jsonl",hf::Kind::Hfdl);keys("4");done();keys("g");
        check(!lab.map && !lab.output.reports && lab.output.fixes.empty(),"broken JSON plotted a fix");
        keys("888");
        open("odd.cu8",hf::Kind::Hfdl);keys("420250\r521931000\r");shot("hfdl-setup");
        keys("7");done();check(lab.output.status.find("IQ pairs")!=std::string::npos,"odd IQ was not rejected");
        keys("888");
    }
    for (auto name:{"wfm.cu8","adsb.cu8","ism.cu8","wh1080.cu8","aprs.wav","acars.wav","ais.dis","rs41.dis",
                   "flex.dis","pocsag.dis","ysf.dis","dmr.dis","m17-voice.wav","vdl2.jsonl"})
        fs::create_symlink(fs::path(argv[4])/name,files/name);
    for (bool light : {false,true}) {
        if (m.light!=light) keys("t");
        open("adsb.cu8",hf::Kind::Adsb);
        keys("42000000\r51090000000\r");shot("adsb-setup");keys("7");done();
        check(lab.output.reports==3 && lab.output.fixes.size()==1 && lab.output.fixes[0].id=="40621D","ADS-B CPR integrity");
        shot("adsb");keys("7");shot("adsb-map");keys("8888");
        open("aprs.wav",hf::Kind::Aprs);keys("7");done();shot("aprs");
        check(lab.output.fixes.size()==1 && lab.output.fixes.front().lat==47.5,"APRS replay fix");
        keys("888");
        open("acars.wav",hf::Kind::Acars);keys("7");done();shot("acars");
        check(lab.output.reports==1 && lab.output.fixes.empty(),"ACARS free text mapped");
        keys("888");
        open("vdl2.jsonl",hf::Kind::Vdl2);keys("4");done();shot("vdl2");
        check(lab.output.text.find("OFFLINE VDL2 TEST")!=std::string::npos && lab.output.fixes.empty(),"VDL export");
        keys("888");
        open("wfm.cu8",hf::Kind::Wfm);
        keys("4240000\r599100000\rb");shot("wfm-setup");keys("7");done();shot("wfm");
        check(lab.input.config.deemphasis==75 && lab.output.audio_samples && lab.output.text.find("PS=ZERODXFM")!=std::string::npos,"muted WFM suppressed metadata");
        keys("888");
        open("ism.cu8",hf::Kind::Ism);keys("4250000\r5433920000\r7");done();shot("ism");
        check(lab.output.reports==2 && lab.output.fixes.empty(),"sensor deduplication");
        keys("888");
        open("wh1080.cu8",hf::Kind::Ism);keys("4250000\r5868140000\r");shot("weather-setup");keys("7");done();shot("wh1080");
        check(lab.output.reports==2 && lab.output.text.find("gust=8.50 m/s")!=std::string::npos,"868 MHz weather");
        keys("888");
        open("m17-voice.wav",hf::Kind::M17);keys("7");done();shot("m17");
        check(lab.output.audio_samples==5760 && lab.muted,"M17 8k to 12k playback");
        keys("888");
        open("dmr.dis",hf::Kind::Dmr);keys("66");shot("dmr-setup");keys("7");
        until([&]{return lab.output.audio_samples>0;});
        check(lab.input.config.slot==2 && lab.output.text.find("TS2")!=std::string::npos,"DMR slot");
        shot("dmr");keys("888");
        for (auto [file,mode]:{std::pair{"pocsag.dis",hf::Kind::Pocsag},{"flex.dis",hf::Kind::Flex},
                {"rs41.dis",hf::Kind::Rs41},{"ais.dis",hf::Kind::Ais},{"ysf.dis",hf::Kind::Ysf}}) {
            open(file,mode);keys("7");done();shot(lab.profile().key);
            check(lab.output.reports>0 && !lab.output.audio_samples,"flat data replay");
            if (mode==hf::Kind::Rs41 || mode==hf::Kind::Ais) {
                check(!lab.output.fixes.empty(),"missing same-frame position");
                keys("7");shot(std::string(lab.profile().key)+"-map");keys("8");
            } else check(lab.output.fixes.empty(),"unreported map position");
            keys("888");
        }
    }
    check(!read_log(state.root/"radio.db",{}).total && !m.search.generation,"lab polluted live reception");
    return 0;
} catch (const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; }
