#include "core/wave.hpp"
#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs=std::filesystem;

namespace {
void check(bool ok,const char* reason) { if (!ok) throw std::runtime_error(reason); }
struct State {
    fs::path root;
    explicit State(const fs::path& dir) {
        fs::create_directories(dir);
        auto pattern=(dir/"state-XXXXXX").string();
        check(mkdtemp(pattern.data()),"temporary directory");
        root=pattern;
        fs::create_directory(root/"recordings");
    }
    ~State() { std::error_code ignored; fs::remove_all(root,ignored); }
};
}

int main(int argc,char** argv) try {
    if (argc!=4) return 2;
    const fs::path shots=argv[1];
    State state(shots);
    auto files=state.root/"recordings";
    fs::create_symlink(fs::absolute(argv[2]),files/"20m.cu8");
    Wave ft4(argv[3]);
    std::vector<int16_t> pcm;
    ft4.blocks([&](auto,auto block,auto) { pcm.insert(pcm.end(),block.begin(),block.end()); return true; });
    // Deliberately incorrect decoder tag. At 1250 Hz the schedule predicts a
    // beacon, not the actual waveform. At 1500 Hz there is no such signal.
    write_audio(files/"probe.wav",{"Test",14098750,"FT8",false},0,pcm);
    Display display;
    Controller vm({.root=state.root,.offline=true,.no_usb=true});
    Screen screen(vm);
    const auto& m=vm.model;
    auto keys=[&](std::string_view input){ for (char key:input) vm.key(key); };
    auto wait=[&](auto predicate) {
        const auto deadline=std::chrono::steady_clock::now()+15s;
        do {
            vm.tick(); lv_timer_handler();
            if (predicate()) return;
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now()<deadline);
        throw std::runtime_error("timeout: "+m.hint+" / "+m.lab.output.status);
    };
    auto shot=[&](std::string name){
        for (bool light:{false,true}) {
            if (m.light!=light) keys("t");
            vm.tick(); lv_timer_handler(); lv_refr_now(nullptr);
            display.screenshot((shots/(name+(light?"-light.png":"-dark.png"))).string());
        }
    };
    keys("757z");
    check(m.page==Page::Lab && m.lab.input.config.kind==hf::Kind::Multi && m.lab.input.channels==1,"split defaults");
    keys("448000\r514086000\r7");
    check(!m.lab.viewing && !m.lab.input.start_ms && !m.hint.empty(),"missing UTC treated as epoch");
    keys("u0\rb48");
    check(m.lab.choosing_channels && !m.lab.input.channels,"empty selection accepted");
    keys("4567");shot("channels");keys("8");shot("setup");
    check(m.lab.input.channels==15 && m.lab.input.start_ms==0,"lost channel selection or explicit epoch");
    keys("7");wait([&]{return m.lab.output.finished;});
    for (const char* expected:{"GJ0KYZ","WO7I","CQ K1ABC FN42","WD4LHT"})
        check(m.lab.output.text.find(expected)!=std::string::npos,expected);
    check(m.lab.output.metadata.hint.starts_with("33 slots") && !m.search.generation,"split replay or live state changed");
    shot("split");
    keys("7");check(m.lab.show_messages,"no access to individual messages");shot("messages");keys("7");
    keys("854800000\r7");wait([&]{return m.lab.output.finished;});
    check(!m.lab.output.reports && m.lab.output.text.empty() && !m.lab.output.status.empty(),"wrong-center results");
    shot("coverage");
    keys("884\r");
    wait([&]{return m.search.status==Status::Finished;});
    check(m.page==Page::Radio && m.search.request.mode==Mode::FT8 && m.rows.empty(),"wrong initial replay mode");
    const auto before=m.search.generation;
    shot("scope");keys("v");wait([&]{return !m.probe.pending;});
    check(m.page==Page::Signal && !m.probe.result.mode && m.probe.schedule.empty(),"off-cursor false positive");
    keys("7\r");check(m.search.generation==before && m.page==Page::Signal,"unknown initiated switch");
    shot("unknown");keys("8fffffv");wait([&]{return !m.probe.pending;});
    check(m.cursor==1250 && m.probe.result.mode==Mode::FT4 && m.probe.schedule.find("4U1UN")!=std::string::npos,"schedule overrode signal evidence");
    shot("proposal");keys("8");
    check(m.search.generation==before && m.search.request.mode==Mode::FT8,"preview changed decoder");
    keys("v");wait([&]{return !m.probe.pending;});keys("7");
    check(m.search.generation!=before && m.search.request.mode==Mode::FT4 && m.search.status==Status::Replay &&
          m.search.current()->dial==14098750 && m.search.current()->receiver.host==files/"probe.wav" &&
          m.controls.mode==Mode::FT8 && m.controls.locked.empty(),"confirmed switch changed source, tuning or live settings");
    wait([&]{return m.search.status==Status::Finished;});
    check(!m.rows.empty() && m.rows.front().text=="CQ K1ABC FN42","confirmed decoder failed");
    check(!read_log(state.root/"radio.db",{}).total,"replay populated live logs");
    return 0;
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
