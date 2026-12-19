#include "core/hunter.hpp"
#include <stdexcept>

using namespace zdx;
using namespace std::chrono_literals;
void check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
int main() {
    constexpr int64_t noon = 1710936000;
    Hunter::Time start{};
    Hunter h;
    Search s;
    Receiver local{.source=Source::Usb, .id="usb"};
    Receiver remote{.source=Source::Spy, .id="remote"};
    check(!h.begin({}, {remote}, {}, noon, start), "no implicit network scanning");
    remote.allow_hunt = true;
    remote.public_directory = true;
    check(!h.begin({}, {remote}, {}, noon, start), "directory receiver not allowed");
    remote.public_directory = false;
    check(!h.begin({.policy=Policy::LocalOnly}, {remote}, {}, noon, start), "USB-only policy");
    check(!h.begin({.locked="absent"}, {remote, local}, {}, noon, start), "must not bypass lock");
    h.bands = 1;
    check(!h.begin({}, {local, remote}, {}, noon, start), "one band doesn't justify retuning");
    h.bands = 5;
    local.high = 14000000;
    check(!h.begin({}, {local}, {}, noon, start), "require two compatible bands");
    local.high = 30000000;
    for (auto [mode, slots] : {std::pair{Mode::FT8,4}, {Mode::FT4,8}, {Mode::JS8,10}, {Mode::WSPR,1}}) {
        check(h.begin({.mode=mode, .locked="usb"}, {remote,local}, {}, noon, start), "locked USB start");
        h.tune(s,start,false);
        check(s.current()->dial==frequencies(mode)[0] && s.fixed() && s.request.locked=="usb", "initial pair");
        const auto id = s.generation;
        s.stream(id,false,true); h.audio(start);
        if (slots > 1) s.decoded(id,false,start);
        s.stream(id,true,false); h.reset_dwell();
        check(!h.due(s,start+200s),"gaps and partial audio cannot finish a slot");
        h.audio(start+1s);
        for (int i=0; i<slots; ++i) {
            check(!h.due(s,start+2s), "premature rotation");
            s.decoded(id,i==0,start+2s);
        }
        check(h.due(s,start+3s) && s.status==Status::Confirmed,"confirmation should not stall Hunter");
        h.tune(s,start+4s,true);
        s.decoded(id,true,start+4s);
        check(s.current()->dial==frequencies(mode)[2] && s.status==Status::Connecting && !h.due(s,start+4s),"skipped band or stale callback");
        h.tune(s,start+5s,true);
        check(s.current()->dial==frequencies(mode)[0],"route wrap");
    }
    remote.session_seconds = 100;
    check(h.begin({.mode=Mode::CW}, {remote}, {}, noon, start),"permitted saved host");
    h.tune(s,start,false);
    h.audio(start+2s);
    check(!h.due(s,start+46s) && h.due(s,start+47s),"CW time measured from first audio");
    h.tune(s,start+47s,true);
    check(!h.expired(start+99s) && h.expired(start+100s),"band hopping must not reset session cap");
    check(h.tune(s,start+100s,true)==Action::Stop && !h.active() && !s.active(),"stop at cap");
    h.watch("k1abc, JA1ABC");
    const Station known{"K1ABC","FN42","USA"}, novel{"JA1ABC","PM95","Japan"};
    check(h.observe(known,Source::Usb).empty(),"normal reception alerted");
    check(h.begin({}, {local}, {}, noon, start),"start for alert check");
    check(h.observe(novel,Source::Replay).empty() && !h.countries.contains("Japan"),"replay poisoned new-country evidence");
    check(h.observe(known,Source::Usb)=="Watch: K1ABC" && h.observe(known,Source::Usb).empty(),"watch deduplication");
    check(h.observe(novel,Source::Usb).find("New: Japan")!=std::string::npos,"missing combined alert");
    check(h.observe({"JA2ABC","","Japan"},Source::Usb).empty() && h.alerts.size()==2,"country deduplication");
    check(h.observe({"G4ABC","","England"},Source::Usb).starts_with("DX: G4ABC"),"unwatched country");
    h.new_countries = false;
    check(h.observe({"VK2AAA","","Australia"},Source::Usb).empty(),"new-country alerts disabled");
}
