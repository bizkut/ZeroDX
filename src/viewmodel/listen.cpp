#include "controller.hpp"
#include "core/listen_bands.hpp"
#include <algorithm>
#include <numeric>
#include <charconv>
#include <ctime>
#include <sstream>

namespace zdx {
using namespace std::chrono_literals;
namespace {
using Panel=ListenView::Panel;
using State=ListenView::State;
std::string memory_key(int row) { return "listen.memory."+std::to_string(row); }
std::optional<ListenView::Preset> recall_preset(const std::string& value) {
    std::istringstream input(value);
    ListenView::Preset p;
    int mode;
    if (!(input>>p.band>>p.step>>mode>>p.tuning.dial>>p.tuning.cut) || p.band<0 ||
        p.band>=int(listen_bands().size()) || p.step<0 || p.step>=int(ListenView::steps.size()) ||
        mode<0 || mode>int(Demod::SAML)) return {};
    p.tuning.demod=Demod(mode);
    if (!p.tuning.valid()) return {};
    return p;
}
}

void Controller::listen_open() {
    auto& m=model;
    auto& v=m.listen;
    open(Page::Listen);
    m.muted=true;
    v.selected=m.controls.locked;
    v.status.clear();
    v.schedule_time=0;
    for (int i=0;i<int(v.memories.size());++i) v.memories[i]=recall_preset(store.get(memory_key(i)));
    audio();
    refresh(!options.no_directory);
}

void Controller::listen_stop(std::string reason) {
    auto& v=model.listen;
    // The radio worker is shared with digital modes. Invalidate queued blocks
    // before changing the displayed dial or permitting a new recording.
    change(model.search.cancel());
    v.source.reset();
    v.scan.pending=v.scan.running=false;
    v.scan.naming=v.scan.holding=-1;
    v.state=State::Setup;
    v.status=std::move(reason);
    listen_deadline={};
}

void Controller::listen_replay(const Receiver& file,Tuning tuning) {
    auto& v=model.listen;
    model.waiting=false;
    listen_stop();
    open(Page::Listen);
    before_replay=v.preset;
    v.preset.tuning=tuning;
    v.panel=Panel::Main;
    v.source=Candidate{file,tuning.dial,"Playback"};
    v.state=State::Replay;
    v.hint.clear();
    audio();
    radio.change(model.search.generation,&*v.source,tuning);
}

void Controller::scan_open(int band) {
    auto& v=model.listen;
    const auto& bank=listen_bands()[band];
    const auto kind=scan_kind(bank);
    if (kind==ScanKind::None) { notify("Scan covers AM, FM broadcast and FM channel banks"); return; }
    listen_stop();
    v.panel=Panel::Scan;
    v.scan={};
    v.scan.band=band;
    v.scan.total=int(band_channels(bank).size());
    v.scan.activity=kind==ScanKind::Activity;
    v.scan.pending=true;
    attempted.clear();
    tune_after=Clock::now();
    model.hint.clear();
}

void Controller::scan_tick(Clock::time_point now) {
    auto& v=model.listen;
    auto& s=v.scan;
    if (s.running || s.naming>=0 || s.holding>=0) {
        const int seconds=int(std::chrono::duration_cast<std::chrono::seconds>(now-scan_started).count());
        if (seconds!=s.seconds) { s.seconds=seconds; dirty=true; }
        if (!s.running) scan_follow(now);
        return;
    }
    if (!s.pending || now<tune_after || enumerating.valid() || fetching.valid()) return;
    const auto& bank=listen_bands()[s.band];
    const auto kind=scan_kind(bank);
    auto channels=band_channels(bank);
    auto req=model.controls;
    req.locked=v.selected;
    // The receiver must pass the whole bank: check both edge channels.
    const auto cut=kind==ScanKind::Carrier?4000:band_cut(bank,bank.demod);
    auto choices=listen_receivers(req,model.receivers,{bank.demod,channels.front(),cut});
    const auto top=listen_receivers(req,model.receivers,{bank.demod,channels.back(),cut});
    std::erase_if(choices,[&](const Receiver& r) {
        // Channel-power scans need wideband IQ: SpyServer or RTL, not KiwiSDR.
        const bool kiwi=r.source==Source::Kiwi || r.source==Source::KiwiIQ;
        return (kind!=ScanKind::Carrier && kiwi) ||
               std::ranges::find(top,r.id,&Receiver::id)==top.end() || std::ranges::find(attempted,r.id)!=attempted.end();
    });
    // Kiwi IQ is narrow: one connection per channel. Prefer wideband sources.
    std::ranges::stable_sort(choices,{},[](const Receiver& r){ return r.source==Source::Kiwi || r.source==Source::KiwiIQ; });
    const bool need_remote=choices.empty() || choices.front().public_directory;
    if (need_remote && (!choices.empty() || req.locked.empty() || req.locked.starts_with("spy:")) &&
        !options.offline && !options.no_directory && req.policy!=Policy::LocalOnly && now-refreshed>=30s) {
        refresh(true); return;
    }
    s.pending=false;
    dirty=true;
    if (choices.empty()) {
        s.status=!attempted.empty()?s.status:v.selected.empty()?"No receiver covers this bank":"Source cannot scan this bank. S to change";
        return;
    }
    const auto& rx=choices.front();
    attempted.push_back(rx.id);
    s.status.clear();
    s.receiver=std::string(label(rx.source))+"  "+(rx.public_directory?rx.host:rx.name);
    s.rx=rx;
    scan_started=now;
    scan_sweep();
}

// One level sweep over the bank on the scan's receiver.
void Controller::scan_sweep() {
    auto& v=model.listen;
    auto& s=v.scan;
    const auto& bank=listen_bands()[s.band];
    // A new generation: events of the previous sweep, hold or naming job
    // can no longer arrive.
    change(model.search.cancel());
    v.source.reset();
    v.state=State::Setup;
    s.holding=s.naming=-1;
    s.running=true;
    s.done=0;
    s.sweep.clear();
    ++s.sweeps;
    const auto plan=scan_plan(bank);
    const Candidate pair{*s.rx,plan.channels.front(),"Scan"};
    radio.change(model.search.generation,&pair,plan);
    dirty=true;
}

// Activity: listen to an active channel on the scan's receiver.
void Controller::scan_hold(size_t hit) {
    auto& v=model.listen;
    auto& s=v.scan;
    const auto& bank=listen_bands()[s.band];
    change(model.search.cancel());
    s.running=false;
    s.holding=int(hit);
    s.row=int(hit);
    s.open_seconds=0;
    scan_tick_at={};
    const Tuning tuning{bank.demod,s.hits[hit].hz,band_cut(bank,bank.demod)};
    v.source=Candidate{*s.rx,tuning.dial,"Activity"};
    v.state=State::Connecting;
    v.carrier=false;
    v.rds.clear();
    audio();
    radio.change(model.search.generation,&*v.source,tuning);
    dirty=true;
}

// Broadcast: tune the station at this step of the naming order in WFM for
// its RDS name; past the last, done.
void Controller::scan_name(size_t step) {
    auto& v=model.listen;
    auto& s=v.scan;
    change(model.search.cancel());
    v.source.reset();
    v.state=State::Setup;
    if (step>=s.order.size()) {
        s.naming=-1;
        s.row=0; // the list from the top
        s.status="Finished";
        dirty=true;
        return;
    }
    const auto hit=size_t(s.order[step]);
    s.naming=int(step);
    s.row=int(hit);
    const Tuning tuning{Demod::WFM,s.hits[hit].hz,200000};
    v.source=Candidate{*s.rx,tuning.dial,"RDS"};
    v.state=State::Connecting;
    v.rds.clear();
    audio();
    // Connection plus a complete name: RDS repeats the 4 name segments
    // several times a second, so 10 s leaves room for a slow connection.
    scan_mark=Clock::now()+10s;
    radio.change(model.search.generation,&*v.source,tuning);
    dirty=true;
}

// Naming deadline, and when an activity hold ends: NFM after 3 s of closed
// squelch, AM (no squelch) 8 s after the audio started.
void Controller::scan_follow(Clock::time_point now) {
    auto& v=model.listen;
    auto& s=v.scan;
    if (s.naming>=0) {
        if (now>=scan_mark) scan_name(size_t(s.naming)+1);
        return;
    }
    if (s.holding<0 || v.state!=State::Live) return;
    const bool nfm=listen_bands()[s.band].demod==Demod::NFM;
    if (nfm && v.carrier) {
        scan_mark=now;
        if (scan_tick_at!=Clock::time_point{}) s.open_seconds+=std::chrono::duration<double>(now-scan_tick_at).count();
    }
    scan_tick_at=now;
    if (now-scan_mark<(nfm?3s:8s)) return;
    if (nfm) {
        // Speech holds the squelch open for seconds; interference and data
        // bursts do not. Two short holds in a row lock the channel out.
        auto& hit=s.hits[size_t(s.holding)];
        hit.misses=s.open_seconds<1.0?hit.misses+1:0;
    }
    scan_sweep();
}

void Controller::air_open() {
    auto& m=model;
    auto& a=m.listen.air;
    if (!a.db) {
        for (const auto& path:{options.root/"airband.tsv",std::filesystem::path(ZDX_AIRBAND_PATH)})
            if (auto db=Airband::load(path)) { a.db=std::make_shared<const Airband>(std::move(*db)); break; }
        if (!a.db) { notify("Airport data missing"); return; }
    }
    m.listen.panel=Panel::Airport;
    a.typing=true;
    a.status.clear();
    m.entry.clear();
    if (!options.offline && !options.no_directory && m.controls.policy!=Policy::LocalOnly &&
        !fetching.valid() && Clock::now()-refreshed>=30s) refresh(true);
}

void Controller::air_key(int c) {
    auto& m=model;
    auto& a=m.listen.air;
    const int delta=c=='f'||c==1001||c=='z'||c==1003?-1:c=='x'||c==1002||c=='c'||c==1004?1:0;
    if (a.typing) {
        if (c==27) { a.typing=false; if (a.results.empty()) m.listen.panel=Panel::Main; }
        else if (c==8) { if (!m.entry.empty()) m.entry.pop_back(); }
        else if (c==13) {
            a.results=a.db->search(m.entry);
            a.row=0;
            a.status=a.results.empty()?"No airport matches "+m.entry:"";
            if (a.results.empty()) return;
            a.typing=false;
            // An exact ICAO/IATA code opens its card directly.
            const auto& first=a.db->airports()[a.results.front()];
            const bool exact=first.ident==m.entry || first.iata==m.entry;
            a.airport=exact || a.results.size()==1 ? a.results.front() : -1;
            a.freq=0;
        } else if (c>=32 && c<127 && m.entry.size()<24)
            m.entry+=char(c>='a' && c<='z' ? c-'a'+'A' : c);
        return;
    }
    if (c=='a') { a.typing=true; a.status.clear(); m.entry.clear(); return; }
    if (const auto* airport=a.current()) {
        const int count=int(airport->frequencies.size());
        if (delta) { a.freq=(a.freq+count+delta)%count; a.status.clear(); }
        else if (c==13) air_listen(a.freq,false);
        else if (c==27) { a.airport=-1; if (a.results.size()<2) m.listen.panel=Panel::Main; }
        return;
    }
    const int count=int(a.results.size());
    if (delta && count) a.row=(a.row+count+delta)%count;
    else if (c==13 && count) { a.airport=a.results[a.row]; a.freq=0; }
    else if (c==27) m.listen.panel=Panel::Main;
}

void Controller::air_listen(int index, bool wait) {
    auto& m=model;
    auto& v=m.listen;
    const auto& airport=*v.air.current();
    const auto& f=airport.frequencies.at(index);
    v.air.freq=index;
    auto req=m.controls;
    req.locked.clear();
    const auto choices=air_receivers(req,m.receivers,airport,f);
    if (choices.empty()) {
        v.panel=Panel::Airport;
        const auto nearest=air_nearest_km(req,m.receivers,airport,f);
        v.air.status="No receiver within "+std::to_string(air_range_km(f.type))+" km"+
            (nearest?"   nearest "+std::to_string(int(*nearest))+" km":m.refreshing?" yet":"");
        return;
    }
    const auto bands=listen_bands();
    auto& p=v.preset;
    p.tuning={Demod::AM,f.carrier_hz,4000};
    p.band=listen_band("Airband");
    p.step=0;
    v.pinned=choices.front().receiver.id;
    v.label=airport.ident+" "+f.type;
    v.panel=Panel::Main;
    v.status.clear(); v.hint.clear(); v.schedule_time=0;
    listen_tune(wait);
}

void Controller::beacon_open() {
    auto& v=model.listen;
    auto& b=v.beacon;
    if (!v.receiving() && !v.playing_file()) { notify("Start listening to a beacon first"); return; }
    if (beacon_job.valid()) return;
    auto window=radio.window();
    // IDs repeat every few to 30 s; ask for enough audio to hear two.
    if (window.samples.size()<size_t(20*sample_rate)) { notify("Listen at least 20 s, then press I"); return; }
    if (!b.list)
        for (const auto& path:{options.root/"ndb.tsv",std::filesystem::path(ZDX_NDB_PATH)})
            if (auto list=BeaconList::load(path)) { b.list=std::make_shared<const BeaconList>(std::move(*list)); break; }
    b.id={};
    b.matches.clear();
    b.dial=v.preset.tuning.dial;
    b.seconds=int(window.samples.size()/sample_rate);
    b.pending=true;
    v.panel=Panel::Beacon;
    beacon_job=std::async(std::launch::async,[pcm=std::move(window.samples)]{ return identify_beacon(pcm); });
}

void Controller::beacon_tick() {
    auto& v=model.listen;
    auto& b=v.beacon;
    if (!beacon_job.valid() || beacon_job.wait_for(0ms)!=std::future_status::ready) return;
    b.id=beacon_job.get();
    b.pending=false;
    if (!b.id.ident.empty() && b.list) {
        std::optional<Point> rx;
        if (v.source && v.source->receiver.lat && v.source->receiver.lon)
            rx=Point{*v.source->receiver.lat,*v.source->receiver.lon};
        b.matches=b.list->matches(b.id.ident,b.dial,rx);
    }
    dirty=true;
}

void Controller::scan_listen(size_t index, bool wait) {
    auto& v=model.listen;
    v.scan.row=int(index);
    v.label.clear();
    v.pinned.clear();
    auto& p=v.preset;
    // HF carriers in AM; broadcast and channel banks in their own mode.
    const auto& bank=listen_bands()[v.scan.band];
    const Demod demod=scan_kind(bank)==ScanKind::Carrier?Demod::AM:bank.demod;
    if (p.tuning.demod!=demod) p.tuning={demod,0,demod==Demod::AM && bank.high<=30000000?4000:band_cut(bank,demod)};
    p.tuning.dial=v.scan.hits.at(index).hz;
    p.band=v.scan.band;
    p.step=0;
    v.panel=Panel::Main;
    v.status.clear(); v.hint.clear(); v.schedule_time=0;
    listen_tune(wait);
}

void Controller::listen_tune(bool wait) {
    auto& v=model.listen;
    listen_stop();
    v.state=State::Pending;
    attempted.clear();
    tune_after=Clock::now()+(wait?350ms:0ms);
    model.hint.clear();
    audio();
}

void Controller::listen_tick(Clock::time_point now) {
    auto& v=model.listen;
    beacon_tick();
    if (v.playing_file()) return;
    scan_tick(now);
    const auto& tuning=v.preset.tuning;
    const auto utc=std::time(nullptr);
    if (v.schedule_time!=utc) {
        v.schedule_time=utc;
        auto matches=model.dx.schedule->likely(tuning.dial,utc);
        std::string hint;
        // A schedule match is a guess, not an identification. The line clips,
        // so the station name comes first.
        if (!matches.empty()) hint="Likely: "+matches.front().station;
        if (hint!=v.hint) { v.hint=std::move(hint); dirty=true; }
    }
    if (v.source && listen_deadline!=Clock::time_point{} && now>=listen_deadline) {
        listen_stop("Receiver session expired"); return;
    }
    if (v.state!=State::Pending || now<tune_after || enumerating.valid() || fetching.valid()) return;
    auto req=model.controls;
    req.locked=v.selected;
    if (!v.pinned.empty()) req.locked=v.pinned;
    auto choices=listen_receivers(req,model.receivers,tuning);
    std::erase_if(choices,[&](const Receiver& r){return std::ranges::find(attempted,r.id)!=attempted.end();});
    if (req.locked.empty()) skip_refused(choices,[](const Receiver& r){return r.id;});
    const bool need_remote=choices.empty() || choices.front().public_directory;
    if (need_remote && (!choices.empty() || req.locked.empty() || req.locked.starts_with("spy:")) &&
        !options.offline && !options.no_directory && req.policy!=Policy::LocalOnly && now-refreshed>=30s) {
        refresh(true); return;
    }
    if (choices.empty()) {
        listen_stop(!attempted.empty()?v.status:v.selected.empty()?"No receiver covers this passband":"Source unavailable here. S to change");
        return;
    }
    auto& rx=choices.front();
    attempted.push_back(rx.id);
    if (rx.session_seconds) listen_deadline=now+std::chrono::seconds(rx.session_seconds);
    v.source=Candidate{std::move(rx),tuning.dial,"Listen"};
    v.state=State::Connecting;
    v.status.clear();
    v.carrier=false;
    v.rds.clear();
    radio.change(model.search.generation,&*v.source,tuning);
    dirty=true;
}

void Controller::listen_event(const RadioEvent& event) {
    auto& v=model.listen;
    auto& s=v.scan;
    if (s.running && event.generation==model.search.generation) {
        const auto kind=scan_kind(listen_bands()[s.band]);
        if (event.kind==RadioEvent::Scan) {
            s.done+=int(event.levels.size());
            const auto utc=std::time(nullptr);
            if (kind==ScanKind::Carrier) {
                for (auto [hz,db]:event.levels) {
                    if (db<scan_threshold_db) continue;
                    auto matches=model.dx.schedule->likely(hz,utc);
                    s.hits.push_back({hz,db,matches.empty()?"":matches.front().station});
                }
            } else if (kind==ScanKind::Broadcast) {
                s.sweep.insert(s.sweep.end(),event.levels.begin(),event.levels.end());
            } else {
                // Activity: log every active channel, listen to the strongest.
                s.failures=0;
                std::optional<size_t> loudest;
                float best=0;
                for (auto [hz,db]:event.levels) {
                    if (db<power_threshold_db) continue;
                    auto it=std::ranges::lower_bound(s.hits,hz,{},&ListenView::Hit::hz);
                    if (it==s.hits.end() || it->hz!=hz) it=s.hits.insert(it,{hz,db,channel_name(listen_bands()[s.band],hz)});
                    it->db=db; ++it->count; it->last=utc;
                    if (db>best && !it->locked_out()) { best=db; loudest=size_t(it-s.hits.begin()); }
                }
                if (loudest) { scan_hold(*loudest); return; }
            }
        } else if (event.kind==RadioEvent::End && kind==ScanKind::Activity) {
            scan_sweep();
            return;
        } else if (event.kind==RadioEvent::Error && kind==ScanKind::Activity && s.sweeps>1 && ++s.failures<=3) {
            // A receiver that worked before: reconnect rather than end the scan.
            scan_sweep();
            return;
        } else if (event.kind==RadioEvent::End && kind==ScanKind::Broadcast) {
            // Stations are the local peaks: a strong station also lifts the
            // channels 100 kHz either side.
            s.running=false;
            const auto& l=s.sweep;
            for (size_t i=0;i<l.size();++i) {
                const bool peak=(i==0 || l[i].db>=l[i-1].db) && (i+1==l.size() || l[i].db>l[i+1].db);
                if (l[i].db>=power_threshold_db && peak) s.hits.push_back({l[i].hz,l[i].db,""});
            }
            s.sweep.clear();
            s.order.resize(s.hits.size());
            std::iota(s.order.begin(),s.order.end(),0);
            std::ranges::stable_sort(s.order,std::greater{},[&](int i){return s.hits[size_t(i)].db;});
            scan_name(0);
            return;
        } else if (event.kind==RadioEvent::End || event.kind==RadioEvent::Error) {
            s.running=false;
            const bool retry=event.kind==RadioEvent::Error && !s.done && s.sweeps<=1 && v.selected.empty() && attempted.size()<3;
            s.status=event.kind==RadioEvent::End?"Finished":event.error;
            if (retry) s.pending=true;
        }
        dirty=true;
        return;
    }
    if (!v.source || event.generation!=model.search.generation) return;
    switch (event.kind) {
    case RadioEvent::Audio:
        if (v.state==State::Connecting) {
            v.state=State::Live;
            if (s.holding>=0) scan_mark=Clock::now();
        }
        break;
    case RadioEvent::Gap: notify("Gap: audio history reset"); break;
    case RadioEvent::Status:
        if (event.status.starts_with("SQ:")) v.carrier=event.status=="SQ:1";
        else if (event.status.starts_with("LK:")) v.carrier=event.status=="LK:1";
        else if (event.status.starts_with("PI:")) {
            v.rds=event.status;
            // A complete programme service name ends this station's wait.
            if (const auto ps=v.rds.find(" PS:");s.naming>=0 && ps!=std::string::npos) {
                s.hits[size_t(s.order[size_t(s.naming)])].station=v.rds.substr(ps+4);
                scan_name(size_t(s.naming)+1);
            }
        }
        break;
    case RadioEvent::End: case RadioEvent::Error: {
        // A station or channel that fails moves the scan on.
        if (s.naming>=0) { scan_name(size_t(s.naming)+1); break; }
        if (s.holding>=0) { scan_sweep(); break; }
        if (v.playing_file()) {
            v.state=State::Finished;
            v.status=event.error.empty()?"Finished":event.error;
            break;
        }
        // Automatic also moves on when the owner refuses apps, which arrives
        // about 10 s into a live stream; a chosen receiver reports it and stays.
        const bool refusal=v.source && note_refusal(v.source->receiver.id,event.error);
        const bool automatic=v.selected.empty() && v.pinned.empty();
        const bool retry=(v.state==State::Connecting || refusal) && automatic && attempted.size()<3;
        listen_stop(event.error.empty()?"Stream ended":event.error);
        if (retry) v.state=State::Pending;
        break;
    }
    default: return;
    }
    dirty=true;
}

void Controller::listen_key(int c) {
    auto& m=model;
    auto& v=m.listen;
    auto& preset=v.preset;
    auto& tune=preset.tuning;
    const auto bands=listen_bands();
    const int delta=c=='f'||c==1001?-1:c=='x'||c==1002?1:0;
    const int across=c=='z'||c==1003?-1:c=='c'||c==1004?1:0;
    auto changed=[&] {
        v.status.clear(); v.schedule_time=0; v.hint.clear(); m.hint.clear();
        v.label.clear(); v.pinned.clear(); // manual tuning leaves the airport card
        if (v.receiving()) listen_tune(true);
    };
    if (v.panel==Panel::Airport) { air_key(c); return; }
    if (v.panel==Panel::Beacon) {
        if (c=='i' || c==13) beacon_open();
        else if (c==27) v.panel=Panel::Main;
        return;
    }
    if (v.panel==Panel::Scan) {
        auto& s=v.scan;
        const int count=int(s.hits.size());
        if ((delta || across) && count) s.row=(s.row+count+delta+across*4)%count;
        else if (c==13 && count) scan_listen(s.row,false);
        else if (c==' ' && s.holding>=0) scan_sweep(); // skip this channel, sweep again
        else if (c=='k' && s.active()) { listen_stop(); s.status="Stopped"; }
        else if (c=='n' && !s.active()) scan_open(s.band);
        else if (c==27) { if (s.active()) listen_stop(); v.panel=Panel::Main; }
        return;
    }
    if (c=='k' && !v.playing_file()) {
        v.panel=Panel::Main; listen_stop(); return;
    }
    if (v.panel!=Panel::Main && c==27) { v.panel=Panel::Main; m.hint.clear(); return; }
    if (v.panel==Panel::Dial) {
        if (c==8 && !m.entry.empty()) m.entry.pop_back();
        else if (c>='0' && c<='9' && m.entry.size()<10) m.entry+=char(c);
        else if (c==13) {
            int hz=0;
            std::from_chars(m.entry.data(),m.entry.data()+m.entry.size(),hz);
            const auto modes=demods_at(hz);
            if (modes.empty()) { notify("Enter 0.1-30 MHz or 25-1000 MHz in Hz"); return; }
            // Stay in the current bank when it holds the frequency, else
            // move to the first bank that does.
            auto holds=[&](const ListenBand& b){ return hz>=b.low && hz<=b.high && demod_range(b.demod,hz); };
            const int before=preset.band;
            auto names=[&](const ListenBand& b){ const auto n=channel_name(b,hz); return holds(b) && !n.empty() && !n.ends_with(" kHz"); };
            if (!names(bands[preset.band])) {
                auto it=std::ranges::find_if(bands,names);
                if (it==bands.end() && !holds(bands[preset.band])) it=std::ranges::find_if(bands,holds);
                if (it!=bands.end()) preset.band=int(it-bands.begin());
            }
            const auto& band=bands[preset.band];
            // Entering an FM bank, or leaving FM for another bank, takes the
            // bank's mode; HF entries keep the chosen AM/SSB mode.
            const bool fm_bank=band.demod==Demod::NFM || band.demod==Demod::WFM;
            if (preset.band!=before && holds(band) && (fm_bank || tune.fm()))
                tune={band.demod,hz,band_cut(band,band.demod)};
            else if (!demod_range(tune.demod,hz)) {
                const auto d=holds(band)?band.demod:modes.front();
                tune={d,hz,holds(band)?band_cut(band,d):default_cut(d)};
            }
            tune.dial=hz;
            // Direct entry need not be on the current regional raster.
            if (!holds(band) || channel_name(band,hz).empty())
                preset.step=tune.demod==Demod::AM?3:tune.demod==Demod::WFM?7:tune.fm()?4:2;
            else if (preset.band!=before) preset.step=0; // a channel of another bank follows its raster
            v.panel=Panel::Main; changed();
        }
        return;
    }
    if (v.panel==Panel::Bands) {
        int count=int(bands.size());
        v.row=(v.row+count+delta+across*5)%count;
        if (c=='n') { scan_open(v.row); return; }
        if (c==13) {
            const auto& band=bands[v.row];
            preset={{band.demod,band.initial,band_cut(band,band.demod)},v.row,0};
            v.panel=Panel::Main; changed();
        }
        return;
    }
    if (v.panel==Panel::Memory) {
        v.row=(v.row+5+delta)%5;
        auto& memory=v.memories[v.row];
        if (c=='r') {
            std::ostringstream value;
            value<<preset.band<<' '<<preset.step<<' '<<int(tune.demod)<<' '<<tune.dial<<' '<<tune.cut;
            store.set(memory_key(v.row),value.str()); memory=preset; notify("Frequency saved");
        } else if (c==13 && memory) {
            preset=*memory; v.panel=Panel::Main; changed();
        } else if (c==8) { store.set(memory_key(v.row),""); memory.reset(); }
        return;
    }
    if (c==27 || c=='k') {
        const bool file=v.playing_file();
        const bool running=v.receiving();
        listen_stop();
        if (file) { preset=*before_replay; before_replay.reset(); }
        if (!running) { open(file?Page::Files:Page::Home); audio(); }
        return;
    }
    if (c=='m'||c=='-'||c=='+'||c=='=') {
        if (c=='m') m.muted=!m.muted;
        else step_volume(c);
        audio(); return;
    }
    if (delta) { v.cursor=std::clamp(v.cursor+delta*50,0,4000); return; }
    if (c=='[' || c==']' || c=='0') { radio.seek(c=='['?-5:c==']'?5:0); return; }
    if (c=='i') { beacon_open(); return; }
    if (v.playing_file()) {
        if (c==13) {
            v.state=State::Replay;
            v.status.clear();
            m.search.cancel();
            radio.change(m.search.generation,&*v.source,tune);
        }
        return;
    }
    if (c=='b' || c=='g' || c=='d') {
        v.panel=c=='b'?Panel::Bands:c=='g'?Panel::Memory:Panel::Dial;
        v.row=c=='b'?preset.band:0;
        m.entry.clear(); m.hint.clear(); return;
    }
    if (c=='a' && !v.playing_file()) { air_open(); return; }
    if (c=='n' && !v.label.empty() && v.air.current()) {
        // Next frequency of the same airport, on its own nearest receiver.
        const int count=int(v.air.current()->frequencies.size());
        air_listen((v.air.freq+1)%count,v.receiving());
        return;
    }
    if (c=='n') {
        auto& s=v.scan;
        const bool found=s.band==preset.band && !s.hits.empty();
        if (found && v.receiving()) {
            // Next found station above the current dial, wrapping to the lowest.
            auto next=std::ranges::upper_bound(s.hits,tune.dial,{},&ListenView::Hit::hz);
            scan_listen(next==s.hits.end()?0:size_t(next-s.hits.begin()),true);
        } else if (found) v.panel=Panel::Scan;
        else scan_open(preset.band);
        return;
    }
    if (c=='r' && v.state==State::Live) { notify(radio.save(options.root/"recordings",*v.source,tune)); return; }
    if (c=='u' && !v.receiving()) { refresh(true); return; }
    if (c=='s' && !v.receiving()) {
        auto req=m.controls;req.locked.clear();
        auto sources=listen_receivers(req,m.receivers,tune);
        auto it=std::ranges::find(sources,v.selected,&Receiver::id);
        if (it==sources.end()) it=sources.begin(); else ++it;
        v.selected=it==sources.end()?"":it->id;
        v.status=sources.empty()?"No compatible source":"";
    } else if (c==13 && !v.receiving()) listen_tune(false);
    else if (c=='v') {
        const auto modes=demods_at(tune.dial);
        if (modes.size()<2) { notify(std::string(label(tune.demod))+" only on this frequency"); return; }
        auto it=std::ranges::find(modes,tune.demod);
        tune.demod=it==modes.end()||it+1==modes.end()?modes.front():it[1];
        const auto& band=bands[preset.band];
        tune.cut=tune.dial>=band.low && tune.dial<=band.high?band_cut(band,tune.demod):default_cut(tune.demod);
        changed();
    } else if (c=='l') {
        if (tune.demod!=Demod::NFM) { notify("Squelch applies to NFM"); return; }
        v.squelch=!v.squelch;
        radio.squelch(v.squelch);
        notify(v.squelch?"Squelch on":"Squelch off");
    } else if (c=='w') {
        auto widths=tune.cuts();
        auto current=std::ranges::find(widths,tune.cut);
        tune.cut=widths[(current-widths.begin()+1)%widths.size()];
        changed();
    } else if (c=='e') preset.step=(preset.step+1)%v.steps.size();
    else if (across) {
        const int step=v.steps[preset.step];
        const auto [low,high]=*demod_range(tune.demod,tune.dial);
        tune.dial=step?std::clamp(tune.dial+step*across,low,high):step_dial(bands[preset.band],tune.dial,across);
        changed();
    }
}
}
