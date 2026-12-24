#include "src/platform/display.hpp"
#include "src/view/screen.hpp"
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace zdx;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace {
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
struct State {
    fs::path path;
    State() {
        auto dir = (fs::temp_directory_path()/"zdx-ui-XXXXXX").string();
        check(mkdtemp(dir.data()),"temporary directory");
        path = dir;
    }
    ~State() { std::error_code ec; fs::remove_all(path,ec); }
};
struct Socket {
    int fd;
    ~Socket() { close(fd); }
};
void pending(int fd) {
    pollfd event{fd, POLLIN, 0};
    check(poll(&event,1,2000)>0,"no peer response");
}
Socket receive(int listener, unsigned dial) {
    pending(listener);
    int fd = accept(listener,nullptr,nullptr);
    check(fd>=0 && send(fd,"RTL0\0\0\0\5\0\0\0\0",12,0)==12,"header");
    uint8_t commands[25];
    for (int n=0;n<25;) {
        pending(fd);
        int size = recv(fd,commands+n,25-n,0);
        check(size>0,"truncated tune");
        n+=size;
    }
    check(commands[20]==1 && commands[21]==(dial>>24) && commands[22]==uint8_t(dial>>16) &&
          commands[23]==uint8_t(dial>>8) && commands[24]==uint8_t(dial),"wrong actual RF dial");
    return {fd};
}
void released(int fd) {
    pending(fd);
    char b;
    check(recv(fd,&b,1,0)==0,"retained receiver socket");
}
}
int main(int argc, char** argv) try {
    if (argc != 2) return 2;
    State state;
    fs::path out = argv[1];
    fs::create_directories(out);
    Socket listener{socket(AF_INET,SOCK_STREAM,0)};
    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(endpoint);
    check(bind(listener.fd,reinterpret_cast<sockaddr*>(&endpoint),size)==0 && listen(listener.fd,2)==0 &&
          getsockname(listener.fd,reinterpret_cast<sockaddr*>(&endpoint),&size)==0,"loopback bind");
    {
        Store db(state.path/"radio.db");
        auto tick = int64_t(1710936000)*sample_rate;
        Candidate a{{.id="coast",.name="Coastal RX",.lat=35.7,.lon=139.6},14074000};
        db.log(a, Mode::FT8,tick,{{"CQ K1ABC FN42",1100,0},{"CQ G4ABC IO91",1200,0},{"CQ JA1ABC PM95",1530,0}});
        a.receiver = Receiver{.id="mobile",.name="Mobile"};
        a.dial = 7074000;
        db.log(a,Mode::FT4,tick-90000,{{"CQ VK2ABC QF56",800,0}});
        a.receiver.source=Source::Replay;
        db.log(a,Mode::FT4,tick+90000,{{"CQ ZL1ABC RF73",1250,0}});
    }
    Display display;
    Launch launch{.root=state.path,.no_usb=true,.no_directory=true};
    {
        Controller empty(launch);
        empty.key(13); empty.tick();
        check(!empty.model.waiting && !empty.model.refreshing && empty.model.search.status==Status::Failed,"no-directory idle search");
    }
    std::ofstream(state.path/"receivers.json") << R"([{"source":"rtl_tcp","host":"127.0.0.1","name":"Authorized LAN","low":1000000,"high":30000000,"hf_verified":true,"allow_hunt":true,"port":)" << ntohs(endpoint.sin_port) << "}]";
    {
        Controller vm(launch);
        Screen screen(vm);
        const auto& m = vm.model;
        const auto& dx = m.dx;
        auto keys = [&](std::string_view input) { for (char c : input) vm.key(c); };
        auto ready = [&] {
            auto until = std::chrono::steady_clock::now()+3s;
            do {
                vm.tick(); lv_timer_handler();
                if (!dx.loading && dx.history_ready) return;
                std::this_thread::sleep_for(2ms);
            } while (std::chrono::steady_clock::now()<until);
            throw std::runtime_error("log reader did not finish");
        };
        auto save = [&](std::string name) {
            ready(); lv_refr_now(nullptr);
            display.screenshot((out/(name+(m.light ? "-light.png" : "-dark.png"))).string());
        };
        for (bool light : {false,true}) {
            if (m.light!=light) keys("t");
            keys("\033");
            check(!m.quit && m.page==Page::Home,"short Escape quit from Home");
            vm.escape_progress(62);save("escape");vm.escape_progress(0);
            keys("6");
            check(m.page==Page::Receivers && !m.refreshing,"6 opened the wrong page or fetched the public directory");
            keys("6rx45678:8073");save("host");
            check(m.page==Page::Host && m.entry=="rx45678:8073","host digits changed page");
            keys("\033\0337");
            check(m.page==Page::Files,"7 did not open files");
            keys("88");
            check(m.page==Page::Settings,"8 did not open settings");
            keys("4");save("settings-about");
            keys("7");save("about");
            check(m.page==Page::About && !m.search.active(),"About did not open independently of reception");
            keys("8");
            check(m.page==Page::Settings && m.selected==about_row,"Back lost the App information selection");
            keys("\r\033");
            check(m.page==Page::Settings && m.selected==about_row,"Enter/Esc did not return to App information");
            keys("8");save("home");
            keys("4");
            check(m.page==Page::Modes && m.mode_row==0,"4 Mode did not open the mode list at FT8");
            keys("x7");
            check(m.page==Page::Home && m.controls.mode==Mode::FT4,"mode list did not select FT4");
            keys("5");
            check(m.controls.mode==Mode::FT4 && m.controls.dial==14080000,"4 Mode or 5 Band failed");
            save("band");
            keys("d14567800");
            check(m.entry=="14567800" && m.page==Page::Dial,"direct frequency digits changed page");
            // X cycles the mode list order on Home: FT4 -> JS8 -> JS8 Slow,
            // then through every data mode back to FT8.
            keys("\033xx");
            check(m.controls.mode==Mode::JS8Slow && !m.controls.dial,"JS8 speeds not in the mode cycle");
            save("js8slow");
            keys(std::string(std::size(mode_order)-3,'x'));
            check(m.controls.mode==Mode::FT8 && !m.controls.dial,"mode cycle wrap or band reset");
            keys("ja");save("log");
            check(dx.log.total==4 && dx.log.stations==4,"replay entered journal");
            keys("g");save("atlas");keys("\033s");save("sites");
            check(dx.log.sites.size()==2 && dx.log.sites[0].longest && !dx.log.sites[1].longest,"antenna separation");
            keys("5");save("unknown"); keys("84k1abc");save("find");keys("\r");ready();
            check(dx.log.total==1 && dx.log.rows.front().km && dx.log.rows.front().tx.call=="K1ABC","literal search");
            keys("56"); ready(); keys("7"); ready();
            check(dx.log.total==1 && dx.filter.band==20 && dx.filter.mode==Mode::FT8 && dx.filter.receiver_id=="coast","combined filters");
            keys("\r"); save("report"); keys("g");save("path");keys("\033\033a");ready();
            keys("i414100000\r");save("beacon");
            check(!dx.matches.empty() && dx.matches[0].service=="NCDXF beacon" && !m.search.active(),"schedule started a receiver");
            keys("7");save("catalogs");keys("84fn42\r");save("grid");
            check(dx.result.starts_with("Grid center") && dx.note.find("No receiving")!=dx.note.npos,"invented distance");
            keys("\rja1abc\r");save("call");check(dx.result==country_of("JA1ABC") && !dx.result.empty(),"prefix lookup");
            keys("y");
            if (!light) keys("4456ja1abc k1abc\r");
            save("hunter");keys("a");save("alerts");keys("\033\033");
        }
        keys("y8");
        auto first=receive(listener.fd,14074000+60000);
        check(dx.hunter.active() && m.search.fixed(),"hunter did not start locked");
        auto generation=m.search.generation;
        keys("j");ready();keys("\033");
        check(dx.log.total==4 && m.search.generation==generation,"browsing disturbed active hunt");
        keys("n"); released(first.fd);
        auto second=receive(listener.fd,7074000+60000);
        keys("k");released(second.fd);
        check(!dx.hunter.active() && !m.search.active(),"hunter kept scanning after stop");
        vm.key(1005);
        check(m.quit,"held Escape close event did not exit");
    }
    Controller restored(launch);
    check(restored.model.dx.hunter.bands==3 && restored.model.dx.hunter.watched()=="JA1ABC K1ABC" &&
          !restored.model.dx.hunter.active(),"preferences lost or receiver started without consent");
    return 0;
} catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
