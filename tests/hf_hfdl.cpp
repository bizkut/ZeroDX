#include "core/hf/hfdl.hpp"
#include <vector>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unistd.h>
#include <string>
#include <string_view>

namespace {
using namespace zdx::hf;
using SV = std::string_view;

// Synthetic field values in the wire-derived schema of dumphfdl's
// fmtr-json.c, lpdu.c and hfnpdu.c and libacars' ACARS/ARINC formatters.
constexpr SV envelope = R"({"hfdl":{"app":{"name":"dumphfdl","ver":"1.7.0"},"t":{"sec":1700000000,"usec":250000},"freq":8977000,"lpdu":)";
constexpr SV aircraft = R"({"type":"Aircraft","id":45,"ac_info":{"icao":"AB1234"}})";
constexpr SV ground = R"({"type":"Ground station","id":3,"name":"TEST"})";
constexpr SV acars_header = R"("err":false,"crc_ok":true,"more":false,"reassembly":"skipped","reg":".N12345","mode":"2","label":"H1","blk_id":"4","ack":"^","flight":"ZZ1234","msg_num":"M01","msg_num_seq":"A")";
constexpr SV basic = R"({"basic_report":{"lat":12.25,"lon":-34.5,"alt":36000,"ts_sec":123.125,"pos_accuracy_nm":0.25,"nav_redundancy":true,"tcas_avail":true}})";
constexpr SV flight_tag = R"({"flight_id":{"flight_id":"ZZ1234"}})";
constexpr SV frequency = R"("type":{"id":213,"name":"Frequency data"},"flight_id":"ZZ1234","pos":{"lat":12.25,"lon":-34.5},"utc_time":{"hour":22,"min":13,"sec":20},"freq_data":[])";
constexpr int64_t expected_tick = 20400000003000;

void check(bool ok, SV problem) {
    if (!ok) throw std::runtime_error(std::string(problem));
}
std::string replace(std::string s, SV before, SV after) {
    auto i = s.find(before);
    check(i != std::string::npos, "broken fixture replacement");
    s.replace(i, before.size(), after);
    return s;
}
std::string wire(SV payload_fields, bool down = true) {
    std::string s(envelope);
    s += R"({"err":false,"src":)";
    s += down ? aircraft : ground;
    s += R"(,"dst":)";
    s += down ? ground : aircraft;
    s += R"(,"type":{"id":13,"name":"Unnumbered data"},"hfnpdu":{"err":false,)";
    return s.append(payload_fields).append("}}}}");
}
std::string acars(SV message_fields, bool down = true) {
    std::string hf = R"("type":{"id":255,"name":"Enveloped data"},"acars":{)";
    return wire(hf.append(message_fields).append("}"), down);
}
std::string arinc(SV msg_type, SV body_field) {
    std::string a(acars_header);
    a += R"(,"msg_text":"ENCODED PAYLOAD","arinc622":{"msg_type":")";
    a.append(msg_type).append(R"(","crc_ok":true,"gs_addr":"TEST","air_addr":".N12345",)").append(body_field);
    return acars(a.append("}"));
}
std::string adsc(SV tags) {
    std::string a = R"("adsc":{"err":false,"tags":[)";
    return arinc("adsc_msg", a.append(tags).append("]}"));
}
std::string cpdlc(SV first, SV extra = {}) {
    std::string s = R"("cpdlc":{"err":false,"atc_downlink_msg":{"header":{"msg_id":4,"msg_ref":2},"atc_downlink_msg_element_id":)";
    s.append(first);
    if (!extra.empty()) s.append(R"(,"atc_downlink_msg_element_id_seq":[{"atc_downlink_msg_element_id":)").append(extra).append("}]");
    return arinc("fans1a_cpdlc_msg", s.append("}}"));
}

Report one(SV line, SV protocol) {
    auto got = hfdl_reports(line);
    check(got.size() == 1, "expected exactly one validated report");
    check(got.front().protocol == protocol && got.front().tick == expected_tick, "wrong report protocol or time");
    return std::move(got.front());
}
void no_report(SV line, SV why) { check(hfdl_reports(line).empty(), why); }
void fix(const Report& r, double lat, double lon, SV id) {
    check(r.position.has_value(), "expected explicit aircraft position");
    check(r.position->id == id && std::abs(r.position->lat - lat) < 1e-9 &&
          std::abs(r.position->lon - lon) < 1e-9, "incorrect aircraft position or identity");
}

void hfnpdu_tests() {
    auto msg = wire(frequency);
    auto r = one(msg + "\r\n", "HFNPDU");
    check(r.text == "Frequency data; flight=ZZ1234", "wrong HFNPDU text");
    fix(r, 12.25, -34.5, "ZZ1234");
    fix(one(replace(msg, R"("id":13)", R"("id":79)"), "HFNPDU"), 12.25, -34.5, "ZZ1234");

    auto perf = wire(R"("type":{"id":209,"name":"Performance data"},"version":3,"flight_id":"  Z1  ","pos":{"lat":90,"lon":180},"time":{"hour":0,"min":0,"sec":0})");
    fix(one(perf, "HFNPDU"), 90, 180, "Z1");
    auto sys = one(wire(R"("type":{"id":210},"request_data":42)", false), "HFNPDU");
    check(!sys.position && sys.text == "System table request; data=42", "wrong system-table request");
    check(!one(replace(msg, "ZZ1234", "      "), "HFNPDU").position, "used previously cached ICAO identity");
    no_report(wire(frequency, false), "accepted ground-origin aircraft coordinates");
    no_report(wire(R"("type":{"id":208},"version":3,"systable_partial":{"part_num":1,"parts_cnt":2})"), "reported a partial system table");
    no_report(replace(msg, "-34.5", "-180.0001"), "accepted bad longitude");
    no_report(replace(msg, "12.25", "91"), "accepted bad latitude");
    no_report(replace(msg, "12.25", R"("12.25")"), "coerced a coordinate from a string");
    no_report(replace(msg, R"("lat":12.25,)", ""), "accepted incomplete coordinates");
    no_report(replace(msg, R"("hour":22)", R"("hour":25)"), "accepted invalid position time");
    no_report(replace(msg, R"("freq_data":[])", R"("freq_data":{})"), "accepted invalid frequency list");
    no_report(replace(msg, R"("freq_data":[])", R"("freq_data":[{"gs":false}])"), "accepted malformed frequency entry");
    no_report(replace(msg, R"("lpdu":{"err":false)", R"("lpdu":{"err":true)"), "accepted a bad LPDU");
    no_report(replace(msg, R"("lpdu":{"err":false,)", R"("lpdu":{)"), "accepted an LPDU without FCS evidence");
    no_report(replace(msg, R"("hfnpdu":{"err":false)", R"("hfnpdu":{"err":0)"), "accepted an invalid HFNPDU integrity flag");
    no_report(replace(msg, R"("lpdu":)", R"("mpdu":{"err":true},"lpdu":)"), "accepted a combined line with bad MPDU FCS");
    no_report(R"({"hfdl":{"app":{"name":"dumphfdl","ver":"1.7.0"},"t":{"sec":1700000000,"usec":250000},"freq":8977000,"mpdu":{"err":false}}})", "reported a bare MPDU");
}

void acars_tests() {
    std::string plain(acars_header);
    auto msg = acars(plain.append(R"(,"msg_text":" POSITION 12.25:-34.5\r\n \t OK  ")"));
    auto got = one(msg, "ACARS");
    check(!got.position && got.text == "Label H1; aircraft=N12345; flight=ZZ1234: POSITION 12.25:-34.5 OK",
          "plain ACARS normalization or position policy failed");
    no_report(replace(msg, R"("crc_ok":true)", R"("crc_ok":false)"), "accepted bad ACARS CRC");
    no_report(replace(msg, R"("more":false)", R"("more":true)"), "accepted a nonfinal ACARS block");
    no_report(replace(msg, R"("more":false,)", ""), "accepted missing ACARS block marker");
    no_report(replace(msg, R"("skipped")", R"("duplicate")"), "accepted duplicate fragment");
    no_report(replace(msg, R"("skipped")", R"("out of sequence")"), "accepted out-of-sequence fragment");
    no_report(replace(msg, R"("msg_num_seq":"A")", R"("msg_num_seq":"B")"), "accepted orphaned final block");
    no_report(replace(msg, R"("skipped")", R"("complete")"), "reported a plain multi-block message lacking end-to-end CRC");
    no_report(replace(msg, "POSITION", R"(\u001b[2J)"), "exported terminal escape data");
    auto long_text = replace(msg, R"( POSITION 12.25:-34.5\r\n \t OK  )", std::string(1000, 'A'));
    auto clipped = one(long_text, "ACARS");
    check(clipped.text.size() < 300 && clipped.text.ends_with("..."), "did not bound ACARS text preview");
}

void adsc_tests() {
    std::string tags(basic);
    tags.append(",").append(flight_tag);
    auto msg = adsc(tags);
    auto got = one(msg, "ADS-C");
    check(got.text == "Basic report; aircraft=ZZ1234; alt=36000 ft", "wrong ADS-C text");
    fix(got, 12.25, -34.5, "ZZ1234");
    auto complete = replace(replace(msg, R"("skipped")", R"("complete")"),
                            R"("msg_num_seq":"A")", R"("msg_num_seq":"B")");
    fix(one(complete, "ADS-C"), 12.25, -34.5, "ZZ1234");
    fix(one(adsc(basic), "ADS-C"), 12.25, -34.5, "N12345");
    auto icao = adsc(std::string(basic).append(R"(,{"airframe_id":{"icao_id":11211316}})"));
    fix(one(icao, "ADS-C"), 12.25, -34.5, "AB1234");
    check(!one(replace(adsc(basic), R"("air_addr":".N12345")", R"("air_addr":".......")"), "ADS-C").position,
          "borrowed an identity from a separate ACARS or cached LPDU field");
    check(!one(replace(msg, "basic_report", "predicted_route"), "ADS-C").position, "converted waypoint coordinates into an aircraft fix");
    check(!one(replace(msg, "0.25", "-1"), "ADS-C").position, "charted a position when NAV capability was lost");
    no_report(replace(msg, R"("adsc":{"err":false)", R"("adsc":{"err":true)"), "used a partial ADS-C tag list");
    no_report(replace(msg, R"("arinc622":{"msg_type":"adsc_msg","crc_ok":true)",
                          R"("arinc622":{"msg_type":"adsc_msg","crc_ok":false)"), "accepted bad ARINC CRC");
    no_report(replace(msg, "123.125", "4095"), "accepted invalid ADS-C timestamp");
    no_report(replace(msg, R"("nav_redundancy":true)", R"("nav_redundancy":"true")"), "accepted malformed ADS-C status");
    no_report(adsc(std::string(basic).append(",").append(basic)), "accepted duplicate basic reports");
}

void cpdlc_tests() {
    constexpr SV simple = R"({"choice_label":"WILCO","choice":"dM0NULL","data":{}})";
    constexpr SV pos = R"({"choice_label":"[position report]","choice":"dM48PositionReport","data":{"pos_report":{"pos_current":{"choice":"latitudeLongitude","data":{"lat_lon":{"lat":{"deg":12,"min":15,"dir":"north"},"lon":{"deg":34,"min":30,"dir":"west"}}}},"time_at_pos_current":{"hour":1,"min":2},"alt":{"choice":"altitudeFlightLevel","data":{"flight_level":360}}}}})";
    auto base = one(cpdlc(simple), "CPDLC");
    check(base.text == "Downlink; msg=4; ref=2; aircraft=N12345; elements=DM0" && !base.position,
          "bad CPDLC downlink header or element");
    auto got = one(cpdlc(simple, pos), "CPDLC");
    check(got.text.ends_with("elements=DM0,DM48"), "missed supplementary CPDLC element");
    fix(got, 12.25, -34.5, "N12345");
    auto waypoint = replace(std::string(pos), R"("choice":"latitudeLongitude","data":{"lat_lon":{"lat":{"deg":12,"min":15,"dir":"north"},"lon":{"deg":34,"min":30,"dir":"west"}}})",
        R"("choice":"fixName","data":{"fix":"TEST1"})");
    check(!one(cpdlc(waypoint), "CPDLC").position, "charted a named waypoint");
    no_report(cpdlc(replace(std::string(pos), R"("deg":12)", R"("deg":90)")), "charted out-of-bounds position with minutes");
    no_report(cpdlc(replace(std::string(pos), "west", "W")), "charted malformed CPDLC direction");
    no_report(cpdlc(replace(std::string(pos), R"("flight_level":360)", R"("flight_level":"360")")),
              "charted a structurally invalid CPDLC report");
    no_report(cpdlc(pos, pos), "accepted multiple CPDLC current positions");
    no_report(arinc("fans1a_cpdlc_msg", R"("cpdlc":{"err":false})"), "reported empty CPDLC message");
}

void json_tests() {
    auto msg = wire(frequency);
    no_report(SV(msg).substr(0, msg.size() - 1), "accepted partial JSON");
    no_report(msg + "garbage", "accepted junk after record");
    no_report(msg + msg, "accepted two JSON records on a line");
    no_report(msg + '\0', "accepted embedded NUL");
    no_report(msg + std::string(65536, ' '), "did not enforce JSON line bound");
    no_report(replace(msg, "250000", "1000000"), "accepted out-of-range microseconds");
    no_report(replace(msg, "1700000000", "9223372036854775807"), "accepted unsafe sample clock");
    no_report(replace(msg, R"("lpdu":{"err":false)", R"("lpdu":{"err":true,"err":false)"), "accepted duplicate JSON integrity key");
    no_report(replace(msg, R"("lpdu":{"err":false)", R"("lpdu":{"err\u0000bad":false)"), "accepted aliased integrity key");
    no_report(replace(msg, "12.25", "NaN"), "accepted non-finite latitude");
    no_report(replace(msg, "12.25", "1e999"), "accepted overflowing latitude");
    no_report(replace(msg, "dumphfdl", "custom"), "accepted non-native envelope");
}
// Live HFDL through a stand-in dumphfdl on PATH: it records its arguments
// and the CU8 byte count, then prints one native record.
void live_tests() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("zdx-hfdl-" + std::to_string(getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string old_path = std::getenv("PATH") ? std::getenv("PATH") : "";
    setenv("PATH", dir.c_str(), 1);
    check(!helper_installed("dumphfdl"), "found dumphfdl in an empty directory");
    bool refused = false;
    try { HfdlLive(8977000, 12000, {}); } catch (const std::runtime_error&) { refused = true; }
    check(refused, "started without dumphfdl");
    std::ofstream(dir / "record.json") << wire(frequency) << '\n';
    std::ofstream(dir / "dumphfdl") << "#!/bin/sh\necho \"$@\" > '" << (dir / "args").string()
                                    << "'\n/usr/bin/wc -c | /usr/bin/tr -d ' ' > '" << (dir / "bytes").string()
                                    << "'\n/bin/cat '" << (dir / "record.json").string() << "'\n";
    fs::permissions(dir / "dumphfdl", fs::perms::owner_all);
    check(helper_installed("dumphfdl"), "helper on PATH not found");
    std::vector<Report> got;
    {
        HfdlLive live(8977000, 12000, {.report = [&](Report r) { got.push_back(std::move(r)); }});
        std::vector<zdx::IQ> iq(6000, zdx::IQ(0.5f, -1.0f));
        live.push(iq);
        live.push(iq);
    }
    setenv("PATH", old_path.c_str(), 1);
    auto slurp = [&](const char* name) { std::stringstream s; s << std::ifstream(dir / name).rdbuf(); return s.str(); };
    check(slurp("args") == "--iq-file - --sample-format CU8 --sample-rate 12000 --centerfreq 8977 --fft-threads 1 "
                           "--read-buffer-size 6000 --output-queue-hwm 128 --output decoded:json:file:path=- 8977\n",
          "wrong dumphfdl arguments");
    check(slurp("bytes") == "24000\n", "IQ not delivered as complete CU8 pairs");
    check(got.size() == 1 && got.front().protocol == "HFNPDU", "live report not delivered after helper exit");
    fix(got.front(), 12.25, -34.5, "ZZ1234");
    // A helper that exits without reading fails the push instead of the
    // process dying from SIGPIPE.
    std::ofstream(dir / "dumphfdl") << "#!/bin/sh\nexit 0\n";
    setenv("PATH", dir.c_str(), 1);
    bool failed = false;
    try {
        HfdlLive live(8977000, 12000, {});
        std::vector<zdx::IQ> iq(12000);
        for (int i = 0; i < 200; ++i) { usleep(5000); live.push(iq); }
    } catch (const std::runtime_error&) { failed = true; }
    setenv("PATH", old_path.c_str(), 1);
    check(failed, "push to an exited helper did not fail");
    fs::remove_all(dir);
}
} // namespace

int main() {
    live_tests();
    hfnpdu_tests();
    acars_tests();
    adsc_tests();
    cpdlc_tests();
    json_tests();
}
