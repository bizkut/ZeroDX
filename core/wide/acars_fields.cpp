#include "core/wide/acars_fields.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <regex>

namespace zdx::hf {
namespace {
using SV = std::string_view;
using Fields = std::vector<MessageField>;

bool digits(SV s) { return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; }); }
bool airport(SV s) { return s.size() == 4 && std::ranges::all_of(s, [](char c) { return c >= 'A' && c <= 'Z'; }); }
// HHMM, or HHMMSS as some reports use.
std::string clock(SV s) {
    if (!digits(s) || (s.size() != 4 && s.size() != 6)) return {};
    if (s.substr(0, 2) > "23" || s[2] > '5' || (s.size() == 6 && s[4] > '5')) return {};
    std::string out = std::string(s.substr(0, 2)) + ":" + std::string(s.substr(2, 2));
    if (s.size() == 6) out += ":" + std::string(s.substr(4));
    return out + " UTC";
}
SV part(SV text, size_t at, size_t n) { return at + n <= text.size() ? text.substr(at, n) : SV{}; }

// ARINC 620 message types. Labels 10-4~ and 80-8~ are each airline's own.
struct Name { SV label; const char* name; };
constexpr Name names[]{
    {"_\x7f", "Acknowledgement"}, {"Q0", "Link test"}, {"Q1", "Departure/arrival report"},
    {"Q2", "Arrival estimate"}, {"Q3", "Clock update"}, {"Q4", "Voice circuit busy"}, {"Q5", "Unable to deliver uplink"},
    {"Q6", "Voice to data change"}, {"Q7", "Delay report"}, {"QA", "Left the gate"}, {"QB", "Took off"}, {"QC", "Landed"},
    {"QD", "Reached the gate"}, {"QE", "Left the gate"}, {"QF", "Took off"}, {"QG", "Returned to the gate"},
    {"QH", "Left the gate"}, {"QK", "Landed"}, {"QL", "Reached the gate"}, {"QM", "Arrival report"}, {"QN", "Diversion"},
    {"QP", "Left the gate"}, {"QQ", "Took off"}, {"QR", "Landed"}, {"QS", "Reached the gate"},
    {"QT", "Returned to the gate"}, {"SA", "Data link status"}, {"SQ", "Ground station beacon"},
    {"H1", "Aircraft systems"}, {"HX", "Undelivered uplink"}, {"RA", "Ground command"}, {"RB", "Command response"},
    {"C1", "Cockpit printer"}, {"5U", "Weather request"}, {"5Z", "Airline message"}, {"5R", "Position report"},
    {"51", "Clock request"}, {"54", "Voice contact"}, {"57", "Position report"},
    {"A0", "ATC logon"}, {"B0", "ATC logon"}, {"A1", "Oceanic clearance"}, {"B1", "Oceanic clearance request"},
    {"B2", "Oceanic clearance readback"}, {"A3", "Departure clearance"}, {"B3", "Departure clearance request"},
    {"B4", "Departure clearance readback"}, {"A6", "ATC position request"}, {"B6", "Position report to ATC"},
    {"A9", "Airport information"}, {"B9", "Airport information request"},
    {"AA", "Controller message"}, {"BA", "Pilot message to ATC"},
};
constexpr Name units[]{{"M1", "flight management computer"}, {"M2", "flight management computer"},
                       {"M3", "flight management computer"}, {"DF", "condition monitoring"},
                       {"CF", "fault display"}, {"EI", "engine and system display"}};

std::string type(const AcarsMessage& m) {
    std::string name;
    for (auto& n : names) if (n.label == m.label) name = n.name;
    if (name.empty()) {
        const char c = m.label.empty() ? 0 : m.label.front();
        name = (c >= '1' && c <= '4') || c == '8' ? "Airline-defined" : "Other";
    }
    std::string code = m.label == "_\x7f" ? "_DEL" : std::string(m.label);
    // "#M1B...": the unit on board that sent it.
    if (m.label == "H1" && m.down && m.text.size() > 3 && m.text[0] == '#' && m.text[3] == 'B') {
        const auto unit = m.text.substr(1, 2);
        code += " " + std::string(unit);
        for (auto& u : units) if (u.label == unit) name += ", " + std::string(u.name);
    }
    return name + " (" + code + ")";
}

// Where the airports and times sit in departure and arrival messages.
struct Item { const char* name; int at; bool time; };
struct Layout { SV label; Item items[6]; };
constexpr Item from(int at) { return {"From", at, false}; }
constexpr Item to(int at) { return {"To", at, false}; }
constexpr Item out(int at) { return {"Left gate", at, true}; }
constexpr Item off(int at) { return {"Took off", at, true}; }
constexpr Item on(int at) { return {"Landed", at, true}; }
constexpr Item in(int at) { return {"At gate", at, true}; }
constexpr Item eta(int at) { return {"Arrival est.", at, true}; }
constexpr Layout layouts[]{
    {"Q1", {from(0), to(24), out(4), off(8), on(12), in(16)}}, {"Q2", {from(0), eta(4)}},
    {"QA", {from(0), out(4)}}, {"QB", {from(0), off(4)}}, {"QC", {from(0), on(4)}}, {"QD", {from(0), in(4)}},
    {"QE", {from(0), to(8), out(4)}}, {"QF", {from(0), to(8), off(4)}}, {"QG", {from(0), out(4), in(8)}},
    {"QH", {from(0), out(4)}}, {"QK", {from(0), to(8), on(4)}}, {"QL", {from(13), to(0), in(8)}},
    {"QM", {from(8), to(0)}}, {"QN", {to(4), eta(8)}}, {"QP", {from(0), to(4), out(8)}},
    {"QQ", {from(0), to(4), off(8)}}, {"QR", {from(0), to(4), on(8)}}, {"QS", {from(0), to(4), in(8)}},
    {"QT", {from(0), to(4), out(8), in(12)}},
};

void position(Fields& f, double lat, double lon) {
    if (std::abs(lat) > 90 || std::abs(lon) > 180) return;
    char at[48];
    std::snprintf(at, sizeof at, "%.3f %c, %.3f %c", std::abs(lat), lat < 0 ? 'S' : 'N', std::abs(lon), lon < 0 ? 'W' : 'E');
    f.push_back({"Position", at});
}

using Match = std::match_results<SV::const_iterator>;
SV group(const Match& m, int i) { return {m[i].first, m[i].second}; }
double number(const Match& m, int i) { return std::strtod(m[i].str().c_str(), nullptr); }

// Formats that name their own contents, wherever an airline puts them.
void contents(Fields& f, const AcarsMessage& m) {
    const SV text = m.text;
    for (auto& layout : layouts) {
        if (layout.label != m.label) continue;
        for (auto& item : layout.items) {
            if (!item.name) break;
            const auto value = part(text, size_t(item.at), 4);
            if (item.time) { if (auto t = clock(value); !t.empty()) f.push_back({item.name, t}); }
            else if (airport(value)) f.push_back({item.name, std::string(value)});
        }
        return;
    }
    Match r;
    auto route = [&](int a, int b) {
        f.push_back({"From", std::string(group(r, a))});
        f.push_back({"To", std::string(group(r, b))});
    };
    // "0173/24 VIDP/WMKK": flight and day, then the route.
    static const std::regex day_route(R"((?:^|\s)\d{3,4}/\d\d ([A-Z]{4})/([A-Z]{4})(?=\s|$))");
    // "MVTEAA...0173-24VIDPWMKK1345": movement message, estimated arrival.
    static const std::regex movement(R"(^MVTEAA\d+-\d\d([A-Z]{4})([A-Z]{4})(\d{4})\s*$)");
    // Flight management computer progress: "/DTWMKK,32R,98,140345".
    static const std::regex progress(R"(^#M\dBPRG.*?/DT([A-Z]{4}),(\d\d[LRC]?)?,[^,]*,(\d{6}))");
    if (std::regex_search(text.begin(), text.end(), r, movement)) {
        route(1, 2);
        if (auto t = clock(group(r, 3)); !t.empty()) f.push_back({"Arrival est.", t});
    } else if (std::regex_search(text.begin(), text.end(), r, day_route)) {
        if (text.find(" POSRPT ") != SV::npos) f.push_back({"Report", "Position"});
        else if (text.find(" POSWX ") != SV::npos) f.push_back({"Report", "Position and weather"});
        route(1, 2);
    } else if (std::regex_search(text.begin(), text.end(), r, progress)) {
        f.push_back({"Report", "Flight progress"});
        f.push_back({"To", std::string(group(r, 1))});
        if (r[2].matched) f.push_back({"Runway", std::string(group(r, 2))});
        if (auto t = clock(group(r, 3)); !t.empty()) f.push_back({"Arrival est.", t});
    }
    // "N 4.772/E102.844", "+3.097,+101.000" and the flight management
    // computer's "POSN38334W081123" (degrees, minutes and tenths).
    static const std::regex decimal(R"(([NS]) ?(\d{1,3}\.\d{2,4})[ ,/]*([EW]) ?(\d{1,3}\.\d{2,4}))");
    static const std::regex sign(R"(([+-]\d{1,2}\.\d{2,4}), ?([+-]\d{1,3}\.\d{2,4}))");
    static const std::regex minutes(R"(POS([NS])(\d\d)([0-5]\d\d)([EW])([01]\d\d)([0-5]\d\d))");
    if (std::regex_search(text.begin(), text.end(), r, decimal))
        position(f, (group(r, 1) == "S" ? -1 : 1) * number(r, 2), (group(r, 3) == "W" ? -1 : 1) * number(r, 4));
    else if (std::regex_search(text.begin(), text.end(), r, sign)) position(f, number(r, 1), number(r, 2));
    else if (std::regex_search(text.begin(), text.end(), r, minutes))
        position(f, (group(r, 1) == "S" ? -1 : 1) * (number(r, 2) + number(r, 3) / 600),
                 (group(r, 4) == "W" ? -1 : 1) * (number(r, 5) + number(r, 6) / 600));
}

// libacars (MIT), bundled for dumphfdl, decodes the air traffic applications:
// ADS-C reports, CPDLC messages and media advisories. Loaded on first use;
// without it those messages show their text only.
struct Libacars {
    struct Buffer { char* text; size_t length, size; };
    void* (*decode)(const char*, const char*, int) = nullptr;
    int (*prefix)(const char*, int, const char*, int, char*, char*) = nullptr;
    Buffer* (*format)(Buffer*, const void*) = nullptr;
    void (*free_tree)(void*) = nullptr;
    void (*free_text)(Buffer*, bool) = nullptr;
    Libacars() {
        const std::string dir = ZDX_HELPER_DIR;
        if (dir.empty()) return;
        void* lib = dlopen((dir + "/libacars-2.so.2").c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!lib) return;
        decode = reinterpret_cast<decltype(decode)>(dlsym(lib, "la_acars_decode_apps"));
        prefix = reinterpret_cast<decltype(prefix)>(dlsym(lib, "la_acars_extract_sublabel_and_mfi"));
        format = reinterpret_cast<decltype(format)>(dlsym(lib, "la_proto_tree_format_text"));
        free_tree = reinterpret_cast<decltype(free_tree)>(dlsym(lib, "la_proto_tree_destroy"));
        free_text = reinterpret_cast<decltype(free_text)>(dlsym(lib, "la_vstring_destroy"));
        if (!prefix || !format || !free_tree || !free_text) decode = nullptr;
    }
    std::string text(const AcarsMessage& m) const {
        if (!decode || m.text.empty()) return {};
        const std::string label(m.label), text(m.text);
        const int direction = m.down ? 2 : 1; // la_msg_dir
        // "#M1B/B6 ..." in H1: the application follows the unit and its label.
        char unit[3]{}, function[3]{};
        const int skip = std::max(0, prefix(label.c_str(), direction, text.c_str(), int(text.size()), unit, function));
        void* tree = decode(label.c_str(), text.c_str() + std::min(size_t(skip), text.size()), direction);
        if (!tree) return {};
        std::string out;
        if (auto* buffer = format(nullptr, tree)) {
            if (buffer->text) out = buffer->text;
            free_text(buffer, true);
        }
        free_tree(tree);
        return out;
    }
};
} // namespace

Fields acars_app_fields(SV decoded) {
    if (decoded.find("CRC check failed") != SV::npos || decoded.find("Unparseable") != SV::npos) return {};
    // Names a 320 px screen can show; an empty one drops the line.
    static constexpr std::pair<SV, SV> renamed[]{
        {"ADS-C message", ""}, {"FANS-1/A CPDLC Message", ""}, {"CPDLC Uplink Message", ""},
        {"CPDLC Downlink Message", ""}, {"Header", ""}, {"Message data", "Message"}, {"Msg ID", ""}, {"Msg Ref", ""},
        {"NAV unit redundancy", ""}, {"Media Advisory, version 0", ""}, {"Timestamp", "Sent"}, {"Alt", "Altitude"},
        {"Position accuracy", "Accuracy"}, {"True wind direction", "Wind from"}, {"Wind direction", "Wind from"},
        {"Mach speed", "Mach"}, {"Mach number", "Mach"}, {"Available links", "Links"}};
    Fields out;
    std::string lat;
    while (!decoded.empty()) {
        const auto end = std::min(decoded.find('\n'), decoded.size());
        auto line = decoded.substr(0, end);
        decoded.remove_prefix(std::min(end + 1, decoded.size()));
        const auto first = line.find_first_not_of(' ');
        if (first == SV::npos) continue;
        line = line.substr(first);
        const auto colon = line.find(':');
        const bool labeled = colon != SV::npos && (colon + 1 == line.size() || line[colon + 1] == ' ');
        if (!labeled) { out.push_back({"", std::string(line)}); continue; }
        auto name = line.substr(0, colon);
        auto value = line.substr(colon + 1);
        value.remove_prefix(std::min(value.find_first_not_of(' '), value.size()));
        if (name == "Lat") { lat = value; continue; }
        if (name == "Lon") {
            position(out, std::strtod(lat.c_str(), nullptr), std::strtod(std::string(value).c_str(), nullptr));
            continue;
        }
        // "3273.125 sec past hour (:54:33.125)"
        if (const auto past = value.find("(:"); name == "Time" && past != SV::npos) {
            out.push_back({"Time", std::string(value.substr(past + 2, 5)) + " past the hour"});
            continue;
        }
        const auto* rename = std::ranges::find(renamed, name, &std::pair<SV, SV>::first);
        if (rename != std::end(renamed)) {
            if (rename->second.empty()) continue;
            name = rename->second;
        }
        out.push_back({std::string(name), std::string(value)});
    }
    return out;
}

Fields acars_fields(const AcarsMessage& m) {
    static const Libacars library;
    Fields f;
    if (m.repaired.value_or(0))
        f.push_back({"Repaired", *m.repaired == 1 ? "1 wrong bit corrected" : "2 wrong bits corrected"});
    f.push_back({"Type", type(m)});
    if (!m.flight.empty()) f.push_back({"Flight", std::string(m.flight)});
    if (!m.aircraft.empty()) f.push_back({"Aircraft", std::string(m.aircraft)});
    if (m.tick) {
        const auto s = ((*m.tick / sample_rate) % 86400 + 86400) % 86400;
        char at[24];
        std::snprintf(at, sizeof at, "%02d:%02d:%02d UTC", int(s / 3600), int(s / 60 % 60), int(s % 60));
        f.push_back({"Received", at});
    }
    if (auto app = acars_app_fields(library.text(m)); !app.empty()) std::ranges::move(app, std::back_inserter(f));
    else contents(f, m);

    std::string text;
    for (char c : m.text) if (c != '\r') text += c == '\t' ? ' ' : c;
    text.erase(0, std::min(text.find_first_not_of(" \n"), text.size()));
    text.erase(text.find_last_not_of(" \n") + 1);
    f.push_back({"Text", text.empty() ? "None" : text});

    if (m.repaired == 0) f.push_back({"Check", "CRC and parity correct"});
    f.push_back({"Direction", m.down ? "Aircraft to ground" : "Ground to aircraft"});
    if (!m.number.empty()) f.push_back({"Message no.", std::string(m.number)});
    if (m.block > ' ') f.push_back({"Block", std::string(1, m.block)});
    f.push_back({"Replies to", m.ack > ' ' && m.ack != '!' ? std::string("Block ") + m.ack : "Nothing"});
    if (m.mode > ' ') f.push_back({"Mode", std::string(1, m.mode) + (m.mode == '2' ? " (any ground station)" : " (one ground station)")});
    return f;
}
} // namespace zdx::hf
