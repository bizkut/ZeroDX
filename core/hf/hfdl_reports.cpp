#include "core/wide/acars_fields.hpp"
#include "hfdl.hpp"
#include <json.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

namespace zdx::hf {
namespace {
using J = json_object;
using SV = std::string_view;
constexpr size_t max_line = 64 * 1024;
constexpr int max_depth = 32;

bool is(J* v, json_type type) { return json_object_is_type(v, type); }
bool has(J* o, const char* key) { return json_object_object_get_ex(o, key, nullptr); }
J* get(J* o, const char* key) { return json_object_object_get(o, key); }
J* object(J* o, const char* key) {
    auto* v = get(o, key);
    return is(v, json_type_object) ? v : nullptr;
}
std::optional<SV> string(J* o, const char* key, size_t max) {
    auto* v = get(o, key);
    if (!is(v, json_type_string) || size_t(json_object_get_string_len(v)) > max) return {};
    SV s(json_object_get_string(v), json_object_get_string_len(v));
    if (s.find('\0') != SV::npos) return {};
    return s;
}
std::optional<int64_t> integer(J* o, const char* key, int64_t min, int64_t max) {
    auto* v = get(o, key);
    if (!is(v, json_type_int)) return {};
    auto n = json_object_get_int64(v);
    if (n < min || n > max) return {};
    return n;
}
std::optional<double> number(J* o, const char* key, double min, double max) {
    auto* v = get(o, key);
    if (!is(v, json_type_double) && !is(v, json_type_int)) return {};
    auto n = json_object_get_double(v);
    if (!(n >= min && n <= max)) return {};
    return n;
}
bool flag(J* o, const char* key, bool expected) {
    auto* v = get(o, key);
    return is(v, json_type_boolean) && bool(json_object_get_boolean(v)) == expected;
}
J* array(J* o, const char* key, size_t min, size_t max) {
    auto* v = get(o, key);
    if (!is(v, json_type_array)) return nullptr;
    auto n = json_object_array_length(v);
    return n >= min && n <= max ? v : nullptr;
}

// json-c collapses duplicate keys. Count the parsed members and compare with
// the number of unquoted colons; all upstream member names are unescaped ASCII.
bool count_members(J* v, size_t& members) {
    if (is(v, json_type_double)) return std::isfinite(json_object_get_double(v));
    if (is(v, json_type_object)) {
        members += json_object_object_length(v);
        json_object_iter it;
        json_object_object_foreachC(v, it) {
            if (!count_members(it.val, members)) return false;
        }
    } else if (is(v, json_type_array)) {
        for (size_t i = 0; i < json_object_array_length(v); ++i)
            if (!count_members(json_object_array_get_idx(v, i), members)) return false;
    }
    return true;
}
bool unambiguous(SV line, J* root) {
    bool quoted = false, escaped = false, backslash = false;
    size_t colons = 0;
    for (char c : line) {
        if (quoted) {
            if (static_cast<unsigned char>(c) < 32) return false;
            if (backslash) backslash = false;
            else if (c == '\\') escaped = backslash = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
            escaped = false;
        } else if (c == ':') {
            if (escaped) return false; // includes NUL escapes that json-c aliases
            ++colons;
        }
    }
    size_t members = 0;
    return count_members(root, members) && colons == members;
}

bool alnum(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
bool at_least_one_alnum(SV s) { return std::any_of(s.begin(), s.end(), alnum); }
SV trimmed(SV s, char padding) {
    while (!s.empty() && s.front() == padding) s.remove_prefix(1);
    while (!s.empty() && s.back() == padding) s.remove_suffix(1);
    return s;
}
std::optional<SV> flight(J* o, const char* key, size_t max) {
    auto v = string(o, key, max);
    if (!v) return {};
    auto s = trimmed(*v, ' ');
    if (!std::all_of(s.begin(), s.end(), alnum)) return {};
    return s;
}
std::optional<SV> registration(J* o, const char* key) {
    auto v = string(o, key, 7);
    if (!v) return {};
    auto s = trimmed(trimmed(*v, ' '), '.');
    if (!std::all_of(s.begin(), s.end(), [](char c) { return alnum(c) || c == '-'; })) return {};
    return at_least_one_alnum(s) ? s : SV{};
}
void field(std::string& out, SV label, SV value) {
    if (!value.empty()) out.append("; ").append(label).append("=").append(value);
}

bool utc(J* t, bool seconds = true) {
    return integer(t, "hour", 0, 23) && integer(t, "min", 0, 59) &&
           (!seconds || integer(t, "sec", 0, 59));
}
std::optional<int64_t> tick(J* t) {
    constexpr int64_t rate = 12000, max = std::numeric_limits<int64_t>::max();
    auto sec = integer(t, "sec", 0, max / rate);
    auto usec = integer(t, "usec", 0, 999999);
    if (!sec || !usec) return {};
    auto fraction = *usec * rate / 1'000'000;
    if (*sec > (max - fraction) / rate) return {};
    return *sec * rate + fraction;
}
struct Point { double lat, lon; };
std::optional<Point> point(J* o) {
    auto lat = number(o, "lat", -90, 90), lon = number(o, "lon", -180, 180);
    if (!lat || !lon) return {};
    return Point{*lat, *lon};
}
void position(Report& report, Point point, SV id) {
    if (!id.empty()) report.position = Fix{point.lat, point.lon, std::string(id)};
}

bool frequency_groups(J* hf) {
    auto* groups = array(hf, "freq_data", 0, 6);
    if (!groups) return false;
    for (size_t i = 0; i < json_object_array_length(groups); ++i) {
        auto* group = json_object_array_get_idx(groups, i);
        auto* gs = object(group, "gs");
        if (string(gs, "type", 14) != "Ground station" || !integer(gs, "id", 0, 127)) return false;
        for (auto* key : {"listening_on_freqs", "heard_on_freqs"}) {
            auto* list = array(group, key, 0, 20);
            if (!list) return false;
            for (size_t j = 0; j < json_object_array_length(list); ++j) {
                auto* f = json_object_array_get_idx(list, j);
                // This is a kHz value looked up by dumphfdl, not an aircraft position.
                if (!integer(f, "id", 0, 19) ||
                    (has(f, "freq") && !number(f, "freq", 2'000, 30'000))) return false;
            }
        }
    }
    return true;
}

std::optional<bool> downlink(J* lpdu) {
    auto* src = object(lpdu, "src");
    auto* dst = object(lpdu, "dst");
    auto st = string(src, "type", 14), dt = string(dst, "type", 14);
    if (st == "Aircraft" && dt == "Ground station" &&
        integer(src, "id", 0, 255) && integer(dst, "id", 0, 127)) return true;
    if (st == "Ground station" && dt == "Aircraft" &&
        integer(src, "id", 0, 127) && integer(dst, "id", 0, 255)) return false;
    return {};
}

std::optional<Report> adsc(J* msg, bool down, bool disconnect, SV reg, int64_t at) {
    auto* tags = array(msg, "tags", 1, 64);
    if (!flag(msg, "err", false) || !tags) return {};
    Report report{at, "ADS-C", disconnect ? "Disconnect request" : down ? "Downlink" : "Uplink", {}};
    if (disconnect) {
        auto* tag = json_object_array_get_idx(tags, 0);
        auto reason = integer(object(tag, "reason"), "reason_code", 0, 15);
        if (!down || json_object_array_length(tags) != 1 || !reason ||
            json_object_object_length(tag) != 1) return {};
        field(report.text, "aircraft", reg);
        field(report.text, "reason", std::to_string(*reason));
        return report;
    }
    std::optional<Point> fix;
    std::optional<int64_t> alt, icao;
    std::optional<SV> flight_id;
    bool nav_ok = false;
    for (size_t i = 0; i < json_object_array_length(tags); ++i) {
        auto* tag = json_object_array_get_idx(tags, i);
        if (!is(tag, json_type_object) || json_object_object_length(tag) != 1) return {};
        json_object_iter it;
        json_object_object_foreachC(tag, it) {
            if (!is(it.val, json_type_object)) return {};
            auto name = SV(it.key);
            if (!down) {
                if (name == "basic_report" || name == "emerg_basic_report") return {};
                continue;
            }
            if (name == "basic_report" || name == "emerg_basic_report") {
                if (fix) return {}; // ambiguous current position
                fix = point(it.val);
                alt = integer(it.val, "alt", -131072, 131068);
                constexpr std::array accuracies{-1., 30., 15., 8., 4., 1., .25, .05};
                auto accuracy = number(it.val, "pos_accuracy_nm", -1, 30);
                if (!fix || !alt || !accuracy ||
                    std::find(accuracies.begin(), accuracies.end(), *accuracy) == accuracies.end() ||
                    !number(it.val, "ts_sec", 0, 3599.875) ||
                    !is(get(it.val, "nav_redundancy"), json_type_boolean) ||
                    !is(get(it.val, "tcas_avail"), json_type_boolean)) return {};
                nav_ok = *accuracy > 0;
                report.text = name == "basic_report" ? "Basic report" : "Emergency basic report";
            } else if (name == "flight_id") {
                if (flight_id) return {};
                flight_id = flight(it.val, "flight_id", 8);
                if (!flight_id) return {};
            } else if (name == "airframe_id") {
                if (icao) return {};
                icao = integer(it.val, "icao_id", 0, 0xffffff);
                if (!icao) return {};
            }
        }
    }
    char address[6];
    auto id = flight_id.value_or(SV{});
    if (id.empty() && icao && *icao != 0 && *icao != 0xffffff) {
        constexpr SV hex = "0123456789ABCDEF";
        for (int i = 0; i < 6; ++i) address[i] = hex[(*icao >> (20 - 4 * i)) & 15];
        id = SV(address, sizeof address);
    }
    if (id.empty()) id = reg;
    field(report.text, "aircraft", id);
    if (fix) {
        field(report.text, "alt", std::to_string(*alt) + " ft");
        if (nav_ok) position(report, *fix, id);
    } else {
        field(report.text, "tags", std::to_string(json_object_array_length(tags)));
    }
    return report;
}

std::optional<double> angle(J* v, int max, SV positive, SV negative) {
    auto deg = integer(v, "deg", 0, max);
    auto dir = string(v, "dir", 5);
    if (!deg || (dir != positive && dir != negative)) return {};
    auto min = has(v, "min") ? number(v, "min", 0, 59.9) : std::optional{0.0};
    if (!min || (*deg == max && *min != 0)) return {};
    return (*deg + *min / 60.0) * (dir == negative ? -1 : 1);
}
bool cpdlc_altitude(J* altitude) {
    auto choice = string(altitude, "choice", 32);
    auto* data = object(altitude, "data");
    if (choice == "altitudeFlightLevel") return bool(integer(data, "flight_level", 30, 600));
    struct Alt { SV choice; const char* field; SV units; int min, max; };
    constexpr Alt alts[]{
        {"altitudeQNH", "alt_qnh", "ft", 0, 25000},
        {"altitudeQNHMeters", "alt_qnh_meters", "m", 0, 16000},
        {"altitudeQFE", "alt_qfe", "ft", 0, 21000},
        {"altitudeQFEMeters", "alt_qfe_meters", "m", 0, 7000},
        {"altitudeGNSSFeet", "alt_gnss", "ft", 0, 150000},
        {"altitudeGNSSMeters", "alt_gnss_meters", "m", 0, 50000},
        {"altitudeFlightLevelMetric", "flight_level_metric", "m", 1000, 20000},
    };
    for (auto& a : alts) {
        if (choice != a.choice) continue;
        auto* unit = object(data, a.field);
        return string(unit, "unit", 2) == a.units && number(unit, "val", a.min, a.max);
    }
    return false;
}

std::optional<Report> cpdlc(J* msg, bool down, SV kind, SV reg, int64_t at) {
    if (!flag(msg, "err", false)) return {};
    Report report{at, "CPDLC", down ? "Downlink" : "Uplink", {}};
    const char* body_key = down ? "atc_downlink_msg" : "atc_uplink_msg";
    if (has(msg, down ? "atc_uplink_msg" : "atc_downlink_msg")) return {};
    auto* body = object(msg, body_key);
    if (!body) {
        if (kind == "fans1a_cpdlc_msg" || has(msg, body_key)) return {};
        if (kind == "fans1a_cpdlc_connect_request") report.text = "Connect request";
        else if (kind == "fans1a_cpdlc_connect_confirm") report.text = "Connect confirm";
        else report.text = "Disconnect request";
        field(report.text, "aircraft", reg);
        return report;
    }
    auto* header = object(body, "header");
    auto mid = integer(header, "msg_id", 0, 63);
    if (!mid || (has(header, "timestamp") && !utc(object(header, "timestamp")))) return {};
    field(report.text, "msg", std::to_string(*mid));
    if (has(header, "msg_ref")) {
        auto ref = integer(header, "msg_ref", 0, 63);
        if (!ref) return {};
        field(report.text, "ref", std::to_string(*ref));
    }
    field(report.text, "aircraft", reg);
    const char* elem = down ? "atc_downlink_msg_element_id" : "atc_uplink_msg_element_id";
    const char* seq = down ? "atc_downlink_msg_element_id_seq" : "atc_uplink_msg_element_id_seq";
    auto* extra = array(body, seq, 1, 4);
    if (has(body, seq) && !extra) return {};
    std::string codes;
    bool position_report = false;
    auto element = [&](J* v) {
        auto choice = string(v, "choice", 96);
        auto* data = object(v, "data");
        if (!choice || !choice->starts_with(down ? "dM" : "uM") || !data) return false;
        int n = -1;
        auto digits = choice->data() + 2;
        auto last = choice->data() + choice->size();
        auto [end, ec] = std::from_chars(digits, last, n);
        if (ec != std::errc{} || n < 0 || n > (down ? 128 : 182) || end == last ||
            (*digits == '0' && end != digits + 1) || *digits == '-' ||
            !std::all_of(end, last, [](char c) { return alnum(c) || (c >= 'a' && c <= 'z'); })) return false;
        if (!codes.empty()) codes += ',';
        codes += down ? "DM" : "UM";
        codes += std::to_string(n);
        if (!down || n != 48) return true;
        if (position_report || *choice != "dM48PositionReport") return false;
        position_report = true;
        auto* pos = object(data, "pos_report");
        auto* current = object(pos, "pos_current");
        auto repr = string(current, "choice", 32);
        auto* coordinates = object(current, "data");
        if (!repr || !coordinates || !utc(object(pos, "time_at_pos_current"), false) ||
            !cpdlc_altitude(object(pos, "alt"))) return false;
        if (*repr != "latitudeLongitude") {
            return (*repr == "fixName" && string(coordinates, "fix", 8)) ||
                   (*repr == "navaid" && string(coordinates, "navaid", 8)) ||
                   (*repr == "airport" && string(coordinates, "airport", 4)) ||
                   (*repr == "placeBearingDistance" && object(coordinates, "place_bearing_dist"));
        }
        auto* latlon = object(coordinates, "lat_lon");
        auto lat = angle(object(latlon, "lat"), 90, "north", "south");
        auto lon = angle(object(latlon, "lon"), 180, "east", "west");
        if (!lat || !lon) return false;
        position(report, {*lat, *lon}, reg);
        return true;
    };
    if (!element(object(body, elem))) return {};
    if (extra) {
        for (size_t i = 0; i < json_object_array_length(extra); ++i)
            if (!element(object(json_object_array_get_idx(extra, i), elem))) return {};
    }
    field(report.text, "elements", codes);
    return report;
}

// Plain ACARS is printable 7-bit text. Collapse layout whitespace, reject
// other controls and keep a bounded preview; never show ARINC wire payloads.
std::optional<std::string> acars_text(SV text) {
    constexpr size_t limit = 240;
    std::string preview;
    bool space = false, clipped = false;
    for (unsigned char c : text) {
        if (c == ' ' || c == '\r' || c == '\n' || c == '\t') {
            space = !preview.empty();
            continue;
        }
        if (c < 32 || c > 126) return {};
        if (preview.size() + size_t(space) >= limit) {
            clipped = true;
            continue;
        }
        if (space) preview += ' ';
        space = false;
        preview += char(c);
    }
    if (clipped) preview += "...";
    return preview;
}
std::optional<Report> acars(J* msg, bool down, int64_t at) {
    if (!flag(msg, "err", false) || !flag(msg, "crc_ok", true) || !flag(msg, "more", false)) return {};
    auto status = string(msg, "reassembly", 16);
    auto label = string(msg, "label", 2);
    auto block = string(msg, "blk_id", 1);
    auto reg = registration(msg, "reg");
    auto mode = string(msg, "mode", 1), ack = string(msg, "ack", 1);
    auto text = string(msg, "msg_text", max_line);
    if ((status != "skipped" && status != "complete") || !reg || !text ||
        !label || label->size() != 2 || !std::all_of(label->begin(), label->end(), [](char c) {
            return alnum(c) || c == 'd' || c == '_';
        }) || !block || block->empty() || !mode || mode->size() != 1 || !alnum(mode->front()) ||
        !ack || ack->size() != 1 || ack->front() < 32 || ack->front() > 126) return {};
    auto b = block->front();
    if (down ? b < '0' || b > '9' : (b < 'A' || b > 'Z') && b != ' ') return {};
    SV call;
    if (down) {
        auto f = flight(msg, "flight", 6);
        auto s = string(msg, "msg_num_seq", 1);
        auto num = string(msg, "msg_num", 3);
        if (!f || !s || s->size() != 1 || s->front() < 'A' || s->front() > 'Z' ||
            !num || num->size() != 3 || !std::all_of(num->begin(), num->end(), alnum)) return {};
        call = *f;
        if ((status == "skipped") != (*s == "A")) return {};
    }
    if (has(msg, "arinc622")) {
        if (*label != "H1" && *label != "A6" && *label != "AA" && *label != "B6" && *label != "BA") return {};
        auto* arinc = object(msg, "arinc622");
        auto kind = string(arinc, "msg_type", 40);
        auto air = registration(arinc, "air_addr");
        auto gs = string(arinc, "gs_addr", 7);
        if (!flag(arinc, "crc_ok", true) || !kind || !air || !gs ||
            (gs->size() != 4 && gs->size() != 7) || !std::all_of(gs->begin(), gs->end(), alnum)) return {};
        if (*kind == "adsc_msg" || *kind == "adsc_disconnect_request") {
            if (has(arinc, "cpdlc")) return {};
            return adsc(object(arinc, "adsc"), down, *kind == "adsc_disconnect_request", *air, at);
        }
        if (*kind == "fans1a_cpdlc_msg" || *kind == "fans1a_cpdlc_connect_request" ||
            *kind == "fans1a_cpdlc_connect_confirm" || *kind == "fans1a_cpdlc_disconnect_request") {
            if (has(arinc, "adsc")) return {};
            return cpdlc(object(arinc, "cpdlc"), down, *kind, *air, at);
        }
        return {};
    }
    // A final uplink alone can be the tail of a missed sequence; a reassembled
    // plain message has no CRC covering all fragments. ARINC above has one.
    if (!down || status != "skipped") return {};
    auto preview = acars_text(*text);
    if (!preview) return {};
    Report report{at, "ACARS", "Label " + std::string(*label), {}};
    field(report.text, "aircraft", *reg);
    field(report.text, "flight", call);
    if (!preview->empty()) report.text.append(": ").append(*preview);
    const auto number = std::string(*string(msg, "msg_num", 3)) + std::string(*string(msg, "msg_num_seq", 1));
    report.fields = acars_fields({.label = *label == "_d" ? SV("_\x7f") : *label, .aircraft = *reg, .flight = call,
                                  .number = number, .text = *text, .mode = mode->front(),
                                  .ack = ack->front(), .block = b, .tick = at});
    return report;
}

std::optional<Report> lpdu_report(J* lpdu, int64_t at) {
    if (!flag(lpdu, "err", false)) return {};
    auto down = downlink(lpdu);
    auto kind = integer(object(lpdu, "type"), "id", 0, 255);
    if (!down || !kind || (*kind != 0x0d && *kind != 0x1d &&
        (!*down || (*kind != 0x4f && *kind != 0x8f && *kind != 0xbf)))) return {};
    auto* hf = object(lpdu, "hfnpdu");
    if (!flag(hf, "err", false) || has(hf, "unknown_proto")) return {};
    auto type = integer(object(hf, "type"), "id", 0, 255);
    if (!type) return {};
    if (*type == 0xff) return acars(object(hf, "acars"), *down, at);
    if (has(hf, "acars")) return {};
    if (*type == 0xd2) {
        auto data = integer(hf, "request_data", 0, 65535);
        if (!data) return {};
        return Report{at, "HFNPDU", "System table request; data=" + std::to_string(*data), {}};
    }
    if (*type == 0xde) return Report{at, "HFNPDU", "Delayed echo", {}};
    // System table (0xd0) is explicitly partial; don't report its fragment.
    if (!*down || (*type != 0xd1 && *type != 0xd5)) return {};
    bool perf = *type == 0xd1;
    auto id = flight(hf, "flight_id", 6);
    auto p = point(object(hf, "pos"));
    if (!id || !p || !utc(object(hf, perf ? "time" : "utc_time")) ||
        (perf ? !integer(hf, "version", 0, 255) : !frequency_groups(hf))) return {};
    Report report{at, "HFNPDU", perf ? "Performance data" : "Frequency data", {}};
    field(report.text, "flight", *id);
    position(report, *p, *id);
    return report;
}
using Tree = std::unique_ptr<J, decltype(&json_object_put)>;
Tree parse_tree(std::string_view line) {
    Tree empty(nullptr,json_object_put);
    if (line.empty() || line.size() > max_line || line.find('\0') != SV::npos) return empty;
    std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new_ex(max_depth), json_tokener_free);
    if (!parser) return empty;
    json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    std::unique_ptr<J, decltype(&json_object_put)> root(
        json_tokener_parse_ex(parser.get(), line.data(), int(line.size())), json_object_put);
    if (json_tokener_get_error(parser.get()) != json_tokener_success ||
        json_tokener_get_parse_end(parser.get()) != line.size() || !is(root.get(), json_type_object) ||
        !unambiguous(line, root.get())) return empty;
    return root;
}
} // namespace

std::vector<Report> vdl2_reports(std::string_view line) {
    auto root=parse_tree(line);
    if (!root) return {};
    auto* v=object(root.get(),"vdl2");
    auto* app=object(v,"app");
    auto at=tick(object(v,"t"));
    auto* frame=object(v,"avlc");
    if (string(app,"name",16)!="dumpvdl2" || !string(app,"ver",64) || !at || !frame ||
        !integer(v,"freq",136000000,136975000) || !integer(v,"burst_len_octets",11,65535) ||
        has(frame,"unknown_proto") || (has(frame,"err") && !flag(frame,"err",false))) return {};
    auto* from=object(frame,"src");
    auto* to=object(frame,"dst");
    auto address=[](J* o) -> std::optional<SV> {
        auto a=string(o,"addr",6);
        if (!a || a->size()!=6 || a->find_first_not_of("0123456789ABCDEF")!=SV::npos) return {};
        return a;
    };
    auto src=address(from),dst=address(to);
    auto a=string(from,"type",20),b=string(to,"type",20);
    bool down=a=="Aircraft" && b=="Ground station";
    if (!src || !dst || (!down && !(a=="Ground station" && b=="Aircraft"))) return {};
    auto kind=string(frame,"frame_type",1);
    if (kind!="I" && kind!="S" && kind!="U") return {};
    std::string text=std::string(*src)+" -> "+std::string(*dst)+" AVLC "+std::string(*kind);
    if (kind=="I") {
        if (!integer(frame,"rseq",0,7) || !integer(frame,"sseq",0,7) || !is(get(frame,"poll"),json_type_boolean)) return {};
        if (has(frame,"acars")) {
            // dumpvdl2 verifies AVLC FCS. A valid link header does not imply a
            // complete ACARS message. Never parse coordinates from free text.
            auto* msg=object(frame,"acars");
            if (!flag(msg,"err",false) || !flag(msg,"crc_ok",true)) return {};
            auto payload=acars(msg,down,*at);
            if (payload) {
                payload->protocol="VDL2/"+payload->protocol;
                return {std::move(*payload)};
            }
            text+=" (ACARS payload unavailable)";
        } else if (!object(frame,"x25")) return {};
    } else {
        auto cmd=string(frame,"cmd",32);
        if (!cmd || cmd->empty() || !is(get(frame,"pf"),json_type_boolean) || has(frame,"acars") ||
            !std::ranges::all_of(*cmd,[](unsigned char c){return c>=32 && c<=126;})) return {};
        text+=" "+std::string(*cmd);
    }
    return {{*at,"VDL2",std::move(text),{}}};
}

std::vector<Report> hfdl_reports(std::string_view line) {
    auto root=parse_tree(line);
    if (!root) return {};
    auto* hfdl = object(root.get(), "hfdl");
    auto* app = object(hfdl, "app");
    auto version = string(app, "ver", 64);
    auto at = tick(object(hfdl, "t"));
    if (string(app, "name", 8) != "dumphfdl" || !version || version->empty() || !at ||
        !integer(hfdl, "freq", 2'000'000, 30'000'000)) return {};
    // dumphfdl emits one protocol tree per line. mpdu_parse() checks the
    // MPDU header FCS before producing any LPDU trees; LPDU err=false is
    // in turn emitted only after the separate LPDU FCS and header checks.
    if (has(hfdl, "mpdu") || has(hfdl, "spdu")) return {};
    auto report = lpdu_report(object(hfdl, "lpdu"), *at);
    if (!report) return {};
    std::vector<Report> reports;
    reports.push_back(std::move(*report));
    return reports;
}
} // namespace zdx::hf
