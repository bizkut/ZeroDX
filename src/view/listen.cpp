#include "screen.hpp"
#include "core/listen_bands.hpp"
#include <algorithm>
#include <cstdio>

namespace zdx {
namespace {
std::string khz(int hz) {
    char buf[24];
    std::snprintf(buf,sizeof buf,"%d.%03d",hz/1000,hz%1000);
    return buf;
}
// HF in kHz; VHF/UHF in MHz, with 5 decimals for 6.25/8.33 kHz channels.
std::string rf(int hz) {
    if (hz<30000000) return khz(hz);
    char buf[24];
    if (hz%1000==0) std::snprintf(buf,sizeof buf,"%d.%03d",hz/1000000,hz/1000%1000);
    else std::snprintf(buf,sizeof buf,"%d.%05d",hz/1000000,hz%1000000/10);
    return buf;
}
std::string width(Tuning t) {
    if (t.demod==Demod::AM || t.demod==Demod::SAM) return std::to_string(2*t.cut)+" Hz BW";
    if (t.demod==Demod::SAMU || t.demod==Demod::SAML) return std::to_string(t.low())+"-"+std::to_string(t.cut)+" Hz";
    if (t.demod==Demod::NFM) return t.cut<=11000?"12.5k channel":"25k channel";
    if (t.demod==Demod::WFM) return "200 kHz";
    return std::to_string(t.low())+"-"+std::to_string(t.cut)+" Hz";
}
// "PI:ABCD PS:NAME" -> "NAME  PI ABCD"
std::string rds(const std::string& status) {
    const auto ps=status.find(" PS:");
    const auto pi=status.substr(3,4);
    return ps==std::string::npos?"RDS PI "+pi:status.substr(ps+4)+"  PI "+pi;
}
}

void Screen::listen() {
    using std::to_string;
    using Panel=ListenView::Panel;
    using State=ListenView::State;
    const auto& v=m.listen;
    const auto& preset=v.preset;
    const auto& tune=preset.tuning;
    const auto bands=listen_bands();
    const auto& band=bands[preset.band];
    if (v.panel==Panel::Dial) {
        heading("Tune / Hz",label(tune.demod));
        text(10,34,296,"Enter carrier or sideband dial in Hz",p.dim);
        box(8,59,304,40,p.raised,4);
        text(16,66,284,m.entry+"_",p.accent,20);
        text(10,111,300,"100 kHz - 30 MHz    /    e.g. 6070000",p.dim);
        return;
    }
    if (v.panel==Panel::Beacon) {
        const auto& b=v.beacon;
        heading("Beacon ID  "+khz(b.dial)+" kHz","Not for navigation");
        if (b.pending) {
            text(10,46,300,"Reading Morse from the last "+to_string(b.seconds)+" s...",p.accent,14);
            return;
        }
        const auto& id=b.id;
        if (!id.tone_hz) {
            text(10,40,300,"No keyed 400 or 1020 Hz tone",p.mark,14);
            text(10,64,300,"Tune USB to the beacon's carrier frequency, listen 30-60 s, then press 4 Check.",p.dim,12,48);
            return;
        }
        if (id.ident.empty()) {
            text(10,34,300,"Tone heard, ID not read twice",p.mark,14);
            text(10,54,300,"Tone "+to_string(id.tone_hz)+" Hz, +"+to_string(int(id.tone_db))+" dB.  Listen longer or try a nearer receiver.",p.dim,10);
        } else {
            text(10,30,90,id.ident,p.good,24);
            text(100,38,210,"x"+to_string(id.repeats)+"   tone "+to_string(id.tone_hz)+" Hz",p.dim,12);
        }
        text(10,72,300,"Heard: "+(id.text.empty()?std::string("-"):id.text),p.text,10,26);
        if (!id.ident.empty()) {
            if (b.matches.empty()) text(10,100,300,!b.list?"Beacon list unavailable":"Not in the beacon list near this frequency",p.dim,10);
            for (size_t i=0;i<b.matches.size() && i<2;++i) {
                const auto& m=b.matches[i];
                text(10,100+int(i)*14,300,"Likely "+m.beacon->ident+" "+m.beacon->name+" "+m.beacon->country+
                     (m.km?"  "+to_string(int(*m.km))+" km":""),p.accent,10);
            }
        }
        text(10,131,300,"Estimate from a public list. Never use for navigation.",p.dim,10);
        return;
    }
    if (v.panel==Panel::Airport) {
        const auto& a=v.air;
        if (a.typing) {
            heading("Airport","ICAO, IATA or name");
            box(8,40,304,36,p.raised,4);
            text(16,47,284,m.entry+"_",p.accent,20);
            text(10,88,300,a.status.empty()?"e.g. WMKK, KUL or Kuala":a.status,a.status.empty()?p.dim:p.mark,12);
            text(10,112,300,"Data: "+a.db->source(),p.dim,10);
            return;
        }
        if (const auto* airport=a.current()) {
            heading(airport->ident+"  "+airport->name,airport->iata);
            const auto& list=airport->frequencies;
            const int first=std::clamp(a.freq-1,0,std::max(0,int(list.size())-4));
            for (int j=0;j<4 && first+j<int(list.size());++j) {
                const int i=first+j,y=30+22*j;
                const auto& f=list[i];
                if (i==a.freq) { box(5,y,310,21,p.raised,3); box(5,y,3,21,p.accent); }
                text(12,y+4,46,f.type,p.accent,10);
                text(60,y+2,78,khz(f.published_hz/1000).substr(0,7),p.text,14);
                text(140,y+4,172,f.description,p.dim,10);
            }
            // Which receiver Listen would use, from the current receiver list.
            const auto& f=list[a.freq];
            auto req=m.controls; req.locked.clear();
            const auto rx=air_receivers(req,m.receivers,*airport,f);
            std::string line;
            bool ok=!rx.empty();
            if (!a.status.empty() && !ok) line=a.status;
            else if (ok) {
                const auto& r=rx.front();
                line=std::string(label(r.receiver.source))+"  "+(r.receiver.public_directory?r.receiver.host:r.receiver.name)+
                     (r.km?"   "+to_string(int(*r.km))+" km":"   distance unknown");
            } else if (m.refreshing) line="Checking receivers near "+airport->ident+"...";
            else {
                const auto nearest=air_nearest_km(req,m.receivers,*airport,f);
                line="No receiver within "+to_string(air_range_km(f.type))+" km"+
                     (nearest?"   nearest "+to_string(int(*nearest))+" km":"");
            }
            text(8,122,306,line,ok?p.good:p.mark,10);
            if (f.carrier_hz!=f.published_hz) text(8,136,306,"8.33 kHz channel: carrier "+khz(f.carrier_hz)+" kHz",p.dim,10);
            return;
        }
        heading("Airports",to_string(a.results.size())+" found");
        const int first=std::clamp(a.row-2,0,std::max(0,int(a.results.size())-5));
        for (int j=0;j<5 && first+j<int(a.results.size());++j) {
            const int i=first+j,y=30+23*j;
            const auto& airport=a.db->airports()[a.results[i]];
            if (i==a.row) { box(5,y,310,22,p.raised,3); box(5,y,3,22,p.accent); }
            text(12,y+3,50,airport.ident,p.accent);
            text(64,y+4,30,airport.iata,p.dim,10);
            text(96,y+3,216,airport.name,p.text);
        }
        return;
    }
    if (v.panel==Panel::Scan) {
        const auto& s=v.scan;
        const auto& bank=bands[s.band];
        const auto kind=scan_kind(bank);
        const int count=int(s.hits.size());
        const std::string title=kind==ScanKind::Activity?"Activity  ":kind==ScanKind::Broadcast?"Stations  ":"Scan  ";
        heading(title+bank.name,
                s.running?to_string(s.done)+" / "+to_string(s.total):
                s.naming>=0?"RDS "+to_string(s.naming+1)+" / "+to_string(count):
                kind==ScanKind::Activity?to_string(count)+" active":
                to_string(count)+(kind==ScanKind::Broadcast?" stations":" carriers"));
        box(5,28,310,4,p.panel,2);
        if (s.running && s.total) box(5,28,310*s.done/s.total,4,p.accent,2);
        else if (s.naming>=0) box(5,28,310*(s.naming+1)/std::max(1,count),4,p.good,2);
        if (s.hits.empty())
            text(10,62,300,s.pending?"Selecting receiver...":
                 kind==ScanKind::Activity?(s.active()?"Waiting for a transmission...":"No transmissions heard"):
                 kind==ScanKind::Broadcast?(s.active()?"Measuring FM channels...":"No stations found"):
                 s.running?"Listening for AM carriers...":"No AM carriers found",p.dim,14);
        const auto utc=std::time(nullptr);
        const int first=std::clamp(s.row-1,0,std::max(0,count-4));
        for (int j=0;j<4 && first+j<count;++j) {
            const int i=first+j,y=36+22*j;
            const auto& hit=s.hits[i];
            if (i==s.row) { box(5,y,310,21,p.raised,3); box(5,y,3,21,p.accent); }
            const bool now=i==s.holding || (s.naming>=0 && i==s.order[size_t(s.naming)]);
            text(12,y+3,92,rf(hit.hz),now?p.good:p.text,14);
            const int bar=std::clamp(int(hit.db*1.5f),2,60);
            box(106,y+7,bar,7,hit.db>=30?p.good:p.accent,2);
            text(170,y+4,40,to_string(int(hit.db))+" dB",p.dim,10);
            std::string note=hit.station;
            if (kind==ScanKind::Activity) {
                const auto ago=std::max<std::time_t>(0,utc-hit.last);
                note+=(note.empty()?"":"  ")+(hit.locked_out()?std::string("no speech"):
                      to_string(hit.count)+"x  "+(ago<60?to_string(ago)+" s":to_string(ago/60)+" min")+" ago");
            }
            text(212,y+4,100,note,kind==ScanKind::Broadcast && !hit.station.empty()?p.text:p.dim,10);
        }
        const bool nfm=bank.demod==Demod::NFM;
        std::string line=s.pending?"Choosing a receiver that covers the bank":
            s.holding>=0?(v.state!=State::Live?"Tuning "+rf(s.hits[size_t(s.holding)].hz):
                          nfm?(v.carrier?"Squelch open":"Squelch closed: resumes after 3 s"):"AM: holds 8 s")+"   Space skip":
            s.naming>=0?"Reading RDS names   "+s.receiver:
            s.running?s.receiver+"   "+(kind==ScanKind::Activity?"sweep "+to_string(s.sweeps)+"   ":"")+to_string(s.seconds)+" s":
            s.status+(s.seconds?"  in "+to_string(s.seconds)+" s":"");
        if (!s.active() && kind==ScanKind::Carrier && std::ranges::any_of(s.hits,[](const auto& h){return !h.station.empty();}))
            line+="   Names: schedule hints";
        text(8,128,306,line,s.status.empty()||s.status=="Finished"?p.dim:p.mark,10);
        return;
    }
    if (v.panel==Panel::Bands || v.panel==Panel::Memory) {
        const bool memory=v.panel==Panel::Memory;
        heading(memory?"Listen / Memories":"Listen / Bands",memory?"Backspace clears":to_string(v.row+1)+" / "+to_string(bands.size()));
        const int start=memory?0:std::clamp(v.row-2,0,int(bands.size())-5);
        for (int j=0;j<5;++j) {
            const int i=start+j,y=30+23*j;
            if (i==v.row) { box(5,y,310,22,p.raised,3); box(5,y,3,22,p.accent); }
            if (memory) {
                const auto& slot=v.memories[i];
                text(13,y+3,34,"M"+to_string(i+1),p.accent);
                if (!slot) { text(60,y+3,240,"Empty",p.dim); continue; }
                text(60,y+3,51,label(slot->tuning.demod),p.good);
                text(113,y+3,109,khz(slot->tuning.dial)+" kHz",p.text);
                text(224,y+5,85,width(slot->tuning),p.dim,10);
            } else {
                const auto& b=bands[i];
                text(13,y+3,102,b.name,p.text);
                text(119,y+3,47,label(b.demod),p.accent);
                text(170,y+4,140,to_string(b.low/1000)+" - "+to_string(b.high/1000)+" kHz",p.dim,10);
            }
        }
        return;
    }
    const bool file=v.playing_file();
    const bool manual=tune.dial<band.low || tune.dial>band.high;
    std::string bank=manual?"Manual":band.name;
    if (!manual) {
        auto ch=channel_name(band,tune.dial);
        if (!ch.empty() && !ch.ends_with(" kHz")) bank+="  "+ch;
    }
    const int step=v.steps[preset.step];
    const std::string increment=step?to_string(step)+" Hz":listed_band(band)?"Channel":to_string(band.step)+" Hz";
    box(0,0,320,30,p.panel);
    // SAM while receiving: green when locked to the carrier, grey when not
    // (no lock is a normal state, not an error).
    const bool sam=synchronous(tune.demod) && v.receiving();
    box(6,4,47,22,sam?(v.carrier?p.good:p.dim):p.accent,4);
    // SAM-U and SAM-L need a smaller font to fit the badge.
    const std::string_view mode=label(tune.demod);
    if (mode.size()>3) text(9,9,43,std::string(mode),p.bg,10);
    else text(14,7,39,std::string(mode),p.bg,12);
    text(60,3,141,khz(tune.dial),p.text,20);
    text(182,9,31,"kHz",p.dim,10);
    text(225,7,90,m.muted?"MUTED":"VOL  "+to_string(m.volume),m.muted?p.mark:p.good,12);
    if (v.state==State::Setup) {
        text(10,36,149,bank,p.accent,bank.size()>12?12:14);
        text(160,38,151,"Step  "+increment,p.text);
        box(6,60,308,27,p.panel,4);
        auto rx=std::ranges::find(m.receivers,v.selected,&Receiver::id);
        const auto source=v.selected.empty()?"Automatic":rx==m.receivers.end()?"Unavailable":
            std::string(label(rx->source))+"  "+(rx->public_directory?rx->host:rx->name);
        text(12,65,201,source,p.text);
        text(215,67,94,width(tune),p.dim,10);
        if (!v.status.empty()) text(9,93,302,v.status,p.mark,12,32);
        else {
            text(9,93,302,m.refreshing?"Refreshing Airspy...":v.hint.empty()?"Z/C  Tune    E  Step    U  Update":v.hint,p.good,12);
            text(9,113,302,band.demod==Demod::AM && band.high<=30000000?"A  Airport   N  Scan   D  Dial   G  Mem":
                 tune.demod==Demod::NFM?"N  Scan   V  Mode   W  Filter   L  Squelch":
                 tune.demod==Demod::WFM?"N  Scan   V  Mode   D  Dial   G  Mem":
                 band.demod==Demod::AM?"A  Airport   N  Scan   D  Dial   W  Filter":
                 "A  Airport   D  Dial   W  Filter   G  Mem",p.text,12);
        }
        text(9,133,302,"Listen   /   IQ receiver     M  Mute     +/-  Volume",p.dim,10);
        return;
    }
    if (v.state==State::Pending || v.state==State::Connecting) {
        text(12,43,297,v.source?"Tuning receiver":"Selecting receiver",p.accent,16);
        text(12,74,297,v.source?v.source->receiver.name:bank,p.text);
        text(12,105,297,"D  Dial Hz    W  Filter    V  Mode",p.dim);
        return;
    }
    const auto& rx=v.source->receiver;
    text(7,33,135,file?"WAV / "+rx.name:std::string(label(rx.source))+"  "+(rx.public_directory?rx.host:rx.name),p.dim,10);
    text(145,33,89,width(tune),p.accent,10);
    text(238,33,79,file?"Replay":increment,p.good,10);
    waterfall(47,84,v.cursor);
    std::string tail=std::string_view(band.name)=="NDB"?"   I Beacon ID   R Save":"   W Filter   R Save";
    if (tune.demod==Demod::NFM) tail=!v.squelch?"   Squelch off":v.carrier?"   Squelch open":"   Squelch closed";
    if (tune.demod==Demod::WFM) tail=v.rds.empty()?"   No RDS yet":"   "+rds(v.rds);
    if (synchronous(tune.demod)) tail=v.carrier?"   Carrier locked":"   No carrier lock";
    text(7,133,220,file?(v.status.empty()?"Recorded audio  I Beacon ID":v.status):!v.label.empty()?v.label+"   6 Next frequency":
         v.hint.empty()?bank+tail:v.hint,p.dim,10);
    text(237,133,80,to_string(v.cursor)+" Hz",p.accent,10);
}
}
