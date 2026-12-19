#include "screen.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace zdx {
namespace {
using std::to_string;
std::string timestamp(std::time_t value, const char* pattern) {
    std::tm t{};
    gmtime_r(&value, &t);
    char out[40];
    std::strftime(out, sizeof out, pattern, &t);
    return out;
}
std::string distance(std::optional<double> km) {
    return km ? "~" + to_string(std::lround(*km)) + " km" : "";
}
std::string band(int hz) {
    if (auto meters = band_meters(hz)) return to_string(meters) + "m";
    return "-";
}
std::string coords(Point point) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.2f, %.2f", point.lat, point.lon);
    return buf;
}
std::string count(int i, size_t n) { return to_string(i+1) + " / " + to_string(n); }
}

void Screen::journal() {
    const auto& dx = m.dx;
    const auto& log = dx.log;
    if (m.page == Page::Sites) {
        const auto& site = log.sites.at(dx.site);
        heading("Receiving sites", count(dx.site, log.sites.size()));
        text(8,30,302,site.receiver,p.text,16);
        text(8,52,302,site.antenna ? "RX   " + coords(*site.antenna) : "Antenna location unknown",p.dim);
        text(8,74,304,to_string(site.reports) + (site.reports==1 ? " report    " : " reports    ") +
            to_string(site.stations) + (site.stations==1 ? " station" : " stations"),p.accent);
        box(6,95,308,48,p.panel,5);
        text(14,100,283,"LONGEST PATH   /   ESTIMATED",p.dim,10);
        text(14,116,288,site.longest ? site.farthest + "    " + distance(site.longest) : "No located path",p.good,16);
        return;
    }
    if (m.page == Page::Report) {
        const auto& row = log.rows.at(dx.row);
        heading(row.tx.call.empty() ? "Reception" : row.tx.call, distance(row.km));
        text(8,29,304,timestamp(row.tick/sample_rate, "%Y-%m-%d  %H:%M:%S UTC") + "   " + label(row.mode),p.dim,10);
        text(8,46,305,to_string(row.dial) + " + " + to_string(std::lround(row.hz)) + " Hz    " + row.tx.grid,p.accent);
        text(8,64,304,row.text,p.text,12,45);
        text(8,112,305,row.tx.country.empty() ? "Country unknown" : "Prefix: " + row.tx.country,p.good);
        text(8,132,304,"RX  " + row.receiver + (row.antenna ? "    " + coords(*row.antenna) : "    No position"),p.dim,10);
        return;
    }
    heading("Reception log",to_string(log.total) + " / " + to_string(log.stations) + " calls");
    const auto& f = dx.filter;
    std::string filters = f.band ? to_string(f.band)+"m" : "All bands";
    filters += "   /   "; filters += f.mode ? label(*f.mode) : "All modes";
    filters += f.receiver_id.empty() ? "   /   All RX" : "   /   One RX";
    if (!f.query.empty()) filters += "   /   " + f.query;
    text(8,29,304,filters,p.dim,10);
    if (log.rows.empty()) {
        text(10,67,300,dx.loading ? "Reading log..." : "No live reports match",p.text,16);
        text(10,95,304,"Replay does not count as reception.",p.dim);
    } else {
        const int start = dx.row/4*4;
        for (int i = start; i < std::min(start+4,int(log.rows.size())); ++i) {
            const auto& row = log.rows[i];
            const int y = 45+(i-start)*21;
            if (dx.row == i) { box(4,y,312,20,p.raised,3); box(4,y,3,20,p.accent); }
            text(10,y+4,40,timestamp(row.tick/sample_rate,"%H:%M"),p.dim,10);
            text(51,y+3,90,row.tx.call.empty()?row.text:row.tx.call,p.text);
            text(144,y+4,34,band(row.dial),p.accent,10);
            text(179,y+4,40,label(row.mode),p.dim,10);
            text(224,y+3,90,row.km ? distance(row.km) : row.tx.grid,p.good);
        }
        text(8,133,303,count(f.offset+dx.row,log.total)+"    Z/C Page    Enter Read    G Map    S Sites",p.dim,10);
    }
}

void Screen::hunter() {
    const auto& dx = m.dx;
    const auto& h = dx.hunter;
    if (m.page == Page::Alerts) {
        heading("Hunter alerts",to_string(h.alerts.size()) + " retained");
        if (h.alerts.empty()) text(10,67,302,"No watch or new country hits",p.dim);
        const int first = dx.alert/5*5;
        for (int i = first; i < std::min(first+5,int(h.alerts.size())); ++i) {
            const int y = 30+(i-first)*23;
            if (i == dx.alert) box(5,y,310,22,p.raised,3);
            text(11,y+4,298,h.alerts[h.alerts.size()-1-i],p.text);
        }
        return;
    }
    const auto mode = h.active() ? m.search.request.mode : m.controls.mode;
    auto list = frequencies(mode);
    const int periods = Hunter::periods(mode);
    heading("DX Hunter",std::string(label(mode)) + (h.active() ? "   RUNNING" : "   SETUP"));
    for (int i=0; i<int(list.size()); ++i) {
        const int x = 7+i*34;
        bool on = h.bands & (1u<<i);
        box(x,32,32,23,on ? p.accent : p.panel,3);
        text(x+2,37,30,band(list[i]),on ? p.bg : p.dim,10);
        if (i == dx.band) box(x,57,32,3,p.mark,1);
    }
    text(8,66,138,to_string(list.at(dx.band))+" Hz",p.text,14);
    text(151,68,161,periods ? to_string(periods) + " full slots / band" : "45 s / band",p.dim);
    text(8,88,304,"W  Watch: " + (h.watched().empty() ? "none" : h.watched()),p.text);
    text(8,109,184,h.new_countries ? "V  New countries: on" : "V  New countries: off",p.good);
    text(197,109,118,"A  Alerts: " + to_string(h.alerts.size()),p.accent);
    text(8,130,304,h.active() ? "RX  " + m.search.current()->receiver.name : "USB or saved host with allow_hunt",p.dim,10);
}

void Screen::lookup() {
    const auto& dx = m.dx;
    if (m.page == Page::Catalogs) {
        const auto& list = dx.schedule->catalogs;
        const auto& src = list.at(dx.catalog);
        heading("Offline catalogs",count(dx.catalog,list.size()));
        text(9,31,302,src.name,p.text,14,37);
        text(9,70,302,src.version+"    /    "+to_string(src.entries)+" entries",p.accent);
        auto age = (std::time(nullptr)-src.updated)/86400;
        text(9,91,302,timestamp(src.updated,"%Y-%m-%d") + (age<0 ? "    Future date" : "    " + to_string(age) + " days old"),p.dim);
        text(9,112,302,dx.schedule->warning.empty() ? "Nominal schedules only. No live status." : dx.schedule->warning,
             dx.schedule->warning.empty() ? p.dim : p.mark,10,34);
        return;
    }
    heading("Offline lookup",timestamp(dx.as_of,"%H:%M:%S UTC"));
    text(8,32,228,dx.lookup+(dx.frequency ? " Hz" : ""),p.text,18);
    if (dx.frequency) text(239,36,79,dx.region ? "ITU "+to_string(dx.region) : "All ITU",p.dim);
    text(8,58,302,dx.result,p.accent,14);
    box(6,83,308,60,p.panel,4);
    if (dx.frequency && !dx.matches.empty()) {
        const auto& match = dx.matches.at(dx.match);
        text(14,88,292,"LIKELY   /   "+match.service+"    "+count(dx.match,dx.matches.size()),p.mark,10);
        text(14,105,290,match.station,p.text,16);
        text(14,127,290,"Schedule only, not confirmed",p.dim,10);
    } else {
        text(14,94,290,dx.frequency ? "No scheduled match at this UTC" : dx.note,p.dim,12,43);
    }
}

void Screen::intelligence() {
    const auto field = m.dx.field;
    if (field != Field::None) {
        heading(field == Field::Find ? "Search reports" : field == Field::Watch ? "Watch calls" : "Identify", "Offline");
        text(9,39,302,field == Field::Find ? "Call, text, grid, country or receiver" :
            field == Field::Watch ? "Separate calls with spaces" : "Call, Maidenhead grid or exact Hz",p.dim);
        box(7,64,306,36,p.raised,4);
        text(13,74,294,m.entry.substr(m.entry.size()>21 ? m.entry.size()-21 : 0)+"_",p.accent,14);
        text(9,110,302,field == Field::Identify ? "Examples: JA1ABC   FN42   14100000" : "Submit an empty line to clear",p.dim,10);
    } else if (m.page == Page::Lookup || m.page == Page::Catalogs) lookup();
    else if (m.page == Page::Hunt || m.page == Page::Alerts) hunter();
    else journal();
}
}
