#include "screen.hpp"
#include <cstdio>
#include <algorithm>

namespace zdx {
void Screen::lab_channels(unsigned mask) {
    const auto& channels=multi_bands[0].channels;
    heading("20 m channels","4-7 toggle");
    for (size_t i=0;i<4;++i) {
        const bool on=mask&(1u<<i);
        const auto& channel=channels[i];
        const int y=31+int(i)*28;
        box(7,y,306,25,on ? p.raised : p.panel,4);
        text(16,y+5,64,label(channel.mode),on ? p.accent : p.dim);
        text(90,y+5,140,std::to_string(channel.dial)+" Hz",p.text);
        text(253,y+5,53,on ? "ON" : "OFF",on ? p.good : p.dim);
    }
}

void Screen::multi() {
    using std::to_string;
    const auto& v=m.multi;
    const auto& band=multi_bands.at(v.band);
    if (v.picking) {
        heading(std::string(band.name)+" channels","7 channels");
        for (size_t i=0;i<band.channels.size();++i) {
            const bool on=v.mask&(1u<<i);
            const auto& channel=band.channels[i];
            const int y=29+int(i)*17;
            box(7,y,306,16,v.channel==int(i) ? p.raised : p.panel,4);
            if (v.channel==int(i)) box(7,y,3,16,p.accent);
            text(16,y,90,label(channel.mode),on ? p.accent : p.dim,12,15);
            text(110,y,110,to_string(channel.dial)+" Hz",p.text,12,15);
            text(248,y,60,on ? "ON" : "OFF",on ? p.good : p.dim,12,15);
        }
        return;
    }
    if (!v.running) {
        char center[32];
        std::snprintf(center,sizeof center,"%.3f MHz IQ",band.center/1e6);
        heading(std::string("Multi  /  ")+band.name,center);
        auto match=std::ranges::find(m.receivers,v.selected,&Receiver::id);
        const auto source=v.selected.empty()?"Automatic":match==m.receivers.end()?"Unavailable":
            std::string(label(match->source))+"  "+(match->public_directory?match->host:match->name);
        box(7,31,306,36,p.raised,4);
        text(15,39,290,source,p.text,16);
        for (size_t i=0;i<band.channels.size();++i) {
            const bool on=v.mask&(1u<<i);
            const int x=11+int(i)*42;
            box(x,73,40,25,on?p.accent:p.panel,3);
            text(x+2,78,36,short_label(band.channels[i].mode),on?p.bg:p.dim,10,0,LV_TEXT_ALIGN_CENTER);
        }
        if (!v.status.empty()) text(9,104,302,v.status,p.mark,12,43);
        else {
            text(9,105,302,v.pending?"Checking receivers...":m.refreshing?"Updating Airspy...":"SpyServer   /   RTL USB   /   rtl_tcp",p.text);
            text(9,126,302,"48 kS/s minimum   /   IQ only, no audio",p.dim,10);
        }
        return;
    }
    const auto& selected=v.activity[v.channel];
    const std::string title=v.reading?std::string(label(band.channels[v.channel].mode))+"  /  Live":
        std::string("Multi  /  ")+band.name;
    heading(title,v.stopping?"Stopping...":v.rate?to_string(v.rate)+" S/s":"Connecting...");
    text(8,26,208,v.name,p.dim,10,12);
    if (v.tick) {
        const auto seconds=int(v.tick/sample_rate%86400);
        char time[20];
        std::snprintf(time,sizeof time,"%02d:%02d:%02d UTC",seconds/3600,seconds/60%60,seconds%60);
        text(228,26,90,time,p.dim,10,12);
    }
    if (v.reading) {
        if (selected.recent.empty()) text(9,73,302,"No messages yet",p.dim,14);
        else {
            const auto& msg=selected.recent.at(v.row);
            text(9,48,302,to_string(int(msg.hz+0.5f))+" Hz    /    "+to_string(v.row+1)+" of "+to_string(selected.recent.size()),p.accent);
            text(9,70,302,msg.text,p.text,14,78);
        }
        return;
    }
    for (size_t i=0;i<band.channels.size();++i) {
        const auto& ch=band.channels[i];
        const auto& a=v.activity[i];
        const bool on=v.mask&(1u<<i);
        const int y=39+int(i)*14;
        box(6,y,308,13,v.channel==int(i)?p.raised:p.panel,2);
        if (v.channel==int(i)) box(6,y,3,13,p.accent);
        text(12,y,52,short_label(ch.mode),on?p.accent:p.dim,10,13);
        text(66,y,62,to_string(ch.dial),p.dim,10,13);
        if (!on) { text(250,y,55,"Off",p.dim,10,13); continue; }
        const int len=slot_samples(ch.mode);
        if (v.tick) {
            text(134,y,36,to_string((len-v.tick%len+11999)/12000)+"s",p.text,10,13);
            const int w=int(290*(v.tick%len)/len);
            if (w) box(12,y+11,w,2,p.accent);
        }
        text(172,y,57,to_string(a.slots)+(a.slots==1?" slot":" slots"),p.dim,10,13);
        text(232,y,76,to_string(a.messages)+" msg",a.messages?p.good:p.dim,10,13);
    }
    text(9,137,302,selected.recent.empty()?"Waiting for a valid message":selected.recent.front().text,
         selected.recent.empty()?p.dim:p.good,10,12);
}
}
