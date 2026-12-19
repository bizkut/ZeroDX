#include "screen.hpp"
#include <cstdio>
#include <algorithm>

namespace zdx {
void Screen::channels(unsigned mask) {
    heading("20 m channels","4-7 toggle");
    for (size_t i=0;i<channels20.size();++i) {
        const bool on=mask&(1u<<i);
        const auto& channel=channels20[i];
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
    if (v.picking) { channels(v.mask); return; }
    if (!v.running) {
        heading("Multi  /  20 m","14.086 MHz IQ");
        auto match=std::ranges::find(m.receivers,v.selected,&Receiver::id);
        const auto source=v.selected.empty()?"Automatic":match==m.receivers.end()?"Unavailable":
            std::string(label(match->source))+"  "+(match->public_directory?match->host:match->name);
        box(7,31,306,36,p.raised,4);
        text(15,39,290,source,p.text,16);
        for (int i=0;i<4;++i) {
            const bool on=v.mask&(1u<<i);
            box(7+77*i,73,74,25,on?p.accent:p.panel,3);
            text(21+77*i,78,60,label(channels20[i].mode),on?p.bg:p.dim);
        }
        if (!v.status.empty()) text(9,104,302,v.status,p.mark,12,43);
        else {
            text(9,105,302,v.pending?"Checking receivers...":m.refreshing?"Updating Airspy...":"SpyServer   /   RTL USB   /   rtl_tcp",p.text);
            text(9,126,302,"48 kS/s minimum   /   IQ only, no audio",p.dim,10);
        }
        return;
    }
    const auto& selected=v.activity[v.channel];
    heading(v.reading?std::string(label(channels20[v.channel].mode))+"  /  Live":"Multi  /  20 m",
            v.stopping?"Stopping...":v.rate?to_string(v.rate)+" S/s":"Connecting...");
    text(8,28,208,v.name,p.dim,10);
    if (v.tick) {
        const auto seconds=int(v.tick/sample_rate%86400);
        char time[20];
        std::snprintf(time,sizeof time,"%02d:%02d:%02d UTC",seconds/3600,seconds/60%60,seconds%60);
        text(228,28,90,time,p.dim,10);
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
    for (int i=0;i<4;++i) {
        const auto& ch=channels20[i];
        const auto& a=v.activity[i];
        const bool on=v.mask&(1u<<i);
        int y=43+i*22;
        box(6,y,308,20,v.channel==i?p.raised:p.panel,3);
        if (v.channel==i) box(6,y,3,20,p.accent);
        text(13,y+2,54,label(ch.mode),on?p.accent:p.dim);
        text(72,y+4,73,to_string(ch.dial),p.dim,10);
        if (!on) { text(247,y+2,60,"Off",p.dim); continue; }
        const int len=slot_samples(ch.mode);
        if (v.tick) {
            text(150,y+2,47,to_string((len-v.tick%len+11999)/12000)+"s",p.text);
            const int w=int(300*(v.tick%len)/len);
            if (w) box(10,y+18,w,2,p.accent);
        }
        text(194,y+4,55,to_string(a.slots)+(a.slots==1?" slot":" slots"),p.dim,10);
        text(249,y+2,64,to_string(a.messages)+" msg",a.messages?p.good:p.dim);
    }
    text(9,133,302,selected.recent.empty()?"Waiting for a valid message":selected.recent.front().text,
         selected.recent.empty()?p.dim:p.good,10);
}
}
