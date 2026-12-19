#include "core/discovery.hpp"
#include "core/rtl_usb.hpp"

#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace zdx;
std::vector<std::string> device_descriptions;

void require(bool ok, const char* failure) {
    if (!ok) throw std::runtime_error(failure);
}

struct TempDirectory {
    std::filesystem::path path;
    TempDirectory() {
        auto pattern = (std::filesystem::temp_directory_path() / "zerodx-directory.XXXXXX").string();
        if (!mkdtemp(pattern.data())) throw std::runtime_error("cannot create directory fixture");
        path = std::move(pattern);
    }
    ~TempDirectory() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};

void write(const std::filesystem::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
    out.close();
    require(bool(out), "cannot write directory fixture");
}

std::string server(std::string_view host, std::string_view online = "true", bool registered = true,
                   int clients = 1, int port = 5555, bool control = false) {
    return "{\"streamingHost\":\"" + std::string(host) + "\",\"online\":" + std::string(online) +
        ",\"registered\":" + (registered ? "true" : "false") +
        ",\"currentClientCount\":" + std::to_string(clients) + ",\"maxClients\":3,\"streamingPort\":" +
        std::to_string(port) + ",\"fullControlAllowed\":" + (control ? "true" : "false") + R"(,
        "minimumFrequency":1000,"maximumFrequency":30000000,"currentCenterFrequency":14080000,
        "maximumDisplayedBandwidth":20000,"maximumStreamedBandwidth":16000,"maxSessionDuration":90,
        "antennaType":"Dipole","ownerName":"Northern receiver","antennaLocation":{"lat":40,"long":-78.5}})";
}

void eligibility() {
    std::string json = "{\"servers\":[" + server("RX.example.org.") + "," + server("rx.example.org") +
        "," + server("full.example.org", "true", true, 3) + "," + server("offline.example.org", "false") +
        "," + server("unregistered.example.org", "true", false) + "," + server("not-bool.example.org", "1") +
        "," + server("invalid-port.example.org", "true", true, 0, 65536) +
        "," + server("[2606:4700:4700::1111]", "true", true, 0, 123, true);
    for (auto host : {"127.0.0.1", "192.168.1.42", "169.254.169.254", "100.64.0.4", "172.16.0.1", "0x7f.0.0.1",
                     "2130706433", "::ffff:127.0.0.1", "::1", "fe80::1", "fd00::1", "ff02::1", "rx.local",
                     "rx.INTERNAL", "intranet", "user@rx.example.org", "example.org/rx", "example.org:5555",
                     "rx.example.org\\u0000.example.net"})
        json += ',' + server(host);
    auto rows = parse_airspy(json + "]} \n");
    require(rows.size() == 2, "unsafe, full, duplicate or unreachable row shown");
    const auto& rx = rows.front();
    require(rx.id == "spy:rx.example.org:5555" && rx.host == "rx.example.org" && rx.available &&
            rx.public_directory && rx.source == Source::Spy, "public identity or eligibility");
    require(rx.capacity == 2 && rx.session_seconds == 90 && rx.lat == 40 && rx.lon == -78.5 &&
            rx.name == "Northern receiver" && rx.antenna == "Dipole", "lost directory capabilities");
    require(rx.can_control == false && rx.center == 14080000 && rx.bandwidth == 16000 &&
            rx.low == 14070000 && rx.high == 14090000 && rx.advertised_low == 1000 && rx.advertised_high == 30000000,
            "restricted Spy coverage not intersected with the current RF window");
    require(rows.back().id == "spy:[2606:4700:4700::1111]:123" && rows.back().can_control == true &&
            rows.back().low == 1000 && rows.back().high == 30000000, "unrestricted Spy coverage or IPv6 identity");
    require(parse_airspy(R"({"servers":[]})").empty() &&
            parse_airspy("{\"servers\":[" + server("rx.example.org", "false") + "]}").empty(), "valid empty feed");
    for (const auto malformed : {"", "{", "[]", R"({"servers":null})", R"({"servers":[null,{}]})",
                                 R"({"servers":[]} garbage)", R"({"servers":[]} {"servers":[]})"}) {
        bool rejected = false;
        try { parse_airspy(malformed); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "malformed feed accepted as a new snapshot");
    }
}

// One entry of the published KiwiSDR list; every value is a string there.
std::string kiwi(std::string_view url, std::string_view users = "1", std::string_view status = "active",
                 std::string_view offline = "no", std::string_view gps = "(51.1, 5.2)",
                 std::string_view name = "Heppen \xF0\x9F\x93\xA1 0-30 MHz", std::string_view bands = "0-30000000") {
    return "{\"id\":\"9884e38cc06f\",\"status\":\"" + std::string(status) + "\",\"offline\":\"" + std::string(offline) +
        "\",\"name\":\"" + std::string(name) + "\",\"bands\":\"" + std::string(bands) + "\",\"users\":\"" +
        std::string(users) + "\",\"users_max\":\"4\",\"gps\":\"" + std::string(gps) +
        "\",\"loc\":\"Heppen, Belgium\",\"antenna\":\"Longwire\",\"url\":\"" + std::string(url) + "\"}";
}

void kiwi_directory(const std::filesystem::path& path) {
    const std::string script = "// KiwiSDR.com receiver list\nvar kiwisdr_com =\n[\n" +
        kiwi("http://websdr.example.org:8073") + ",\n" + kiwi("http://websdr.example.org:8073/") + ",\n" +
        kiwi("http://rx2.example.org", "0", "active", "no", "(0, 0)", "\xE2\x81\xA3", "10000-32000000") + ",\n" +
        kiwi("http://full.example.org:8073", "4") + ",\n" + kiwi("http://down.example.org:8073", "0", "active", "yes") +
        ",\n" + kiwi("http://old.example.org:8073", "0", "inactive") + ",\n" + kiwi("http://192.168.1.4:8073") + ",\n" +
        kiwi("https://tls.example.org:8073") + ",\n" + kiwi("http://user@at.example.org:8073") + ",\n" +
        kiwi("http://port.example.org:99999") + ",\n" + kiwi("http://bands.example.org:8073", "0", "active", "no",
        "(1, 2)", "x", "30000000-1000") + ",\n" + kiwi("http://[2606:4700:4700::1111]:8074") + ",\n];\n"; // as published
    const auto rows = parse_kiwi(script);
    require(rows.size() == 3, "full, offline, inactive, private, https, malformed or duplicate KiwiSDR shown");
    const auto& rx = rows[0];
    require(rx.id == "kiwi:websdr.example.org:8073" && rx.source == Source::Kiwi && rx.public_directory && rx.available &&
            rx.port == 8073 && rx.capacity == 3 && !rx.idle && rx.low == 0 && rx.high == 30000000,
            "KiwiSDR identity or capacity");
    require(rx.lat == 51.1 && rx.lon == 5.2 && rx.name == "Heppen 0-30 MHz" && rx.antenna == "Longwire" &&
            rx.device == "KiwiSDR", "KiwiSDR position, ASCII name or antenna");
    const auto accents = parse_kiwi("[" + kiwi("http://accents.example.org:8073", "0", "active", "no", "(1, 2)",
                                               "R\xC3\xA1" "dio \xC5\x81\xC3\xB3" "d\xC5\xBA \xF0\x9F\x93\xBB Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87") + "]");
    require(accents.size() == 1 && accents[0].name == "Radio Lodz Zazolc", "accented directory name not transliterated");
    const auto& second = rows[1];
    require(second.id == "kiwi:rx2.example.org:8073" && second.idle && !second.lat && second.name == "Heppen, Belgium" &&
            second.low == 10000 && second.high == 30000000, "default port, (0, 0) position, name fallback or HF limit");
    require(rows[2].id == "kiwi:[2606:4700:4700::1111]:8074", "IPv6 KiwiSDR");
    for (const auto malformed : {"", "var kiwisdr_com = ;", "var kiwisdr_com = [;", "[{\"status\":", "{}"}) {
        bool rejected = false;
        try { parse_kiwi(malformed); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "malformed KiwiSDR list accepted");
    }
    // Offline: the last good list, marked unavailable, with the fetch error.
    std::stop_source stop;
    stop.request_stop();
    write(path, "{\"refreshed\":1700000000,\"receivers\":[" + kiwi("http://websdr.example.org:8073") + "]}");
    const auto stale = refresh_kiwi(path, stop.get_token());
    require(stale.refreshed == 1700000000 && !stale.error.empty() && stale.entries.size() == 1 &&
            !stale.entries[0].available && stale.entries[0].id == "kiwi:websdr.example.org:8073",
            "cached KiwiSDR list shown as fresh");
}

void offline_cache(const std::filesystem::path& path) {
    std::stop_source stop;
    stop.request_stop(); // Test the failure path without opening a socket or doing DNS.
    write(path, "{\"refreshed\":1700000000,\"servers\":[" + server("rx.example.org") + "]}");
    const auto stale = refresh_airspy(path, stop.get_token());
    require(stale.refreshed == 1700000000 && !stale.error.empty() && stale.entries.size() == 1 &&
            stale.entries[0].host == "rx.example.org" && !stale.entries[0].available, "cached availability shown as fresh");
    const auto again = refresh_airspy(path, stop.get_token());
    require(again.refreshed == stale.refreshed && again.entries.size() == 1, "failed refresh replaced last good cache");
    write(path, R"({"refreshed":1700000001,"servers":[]})");
    const auto empty = refresh_airspy(path, stop.get_token());
    require(empty.refreshed == 1700000001 && empty.entries.empty() && !empty.error.empty(), "lost last good empty refresh");
    write(path, R"({"refreshed":1700000001,"servers":null})");
    const auto broken = refresh_airspy(path, stop.get_token());
    require(!broken.refreshed && broken.entries.empty() && broken.error == stale.error, "invalid cache fabricated freshness");
}

void profiles(const std::filesystem::path& path) {
    write(path, R"([
        {"source":"kiwi","host":"Kiwi.local","name":"Garden","favorite":true,"lat":0,"lon":100,"region":"AS"},
        {"source":"kiwi-iq","host":"::1","port":8074,"id":"loop-iq"},
        {"source":"spy","host":"192.168.0.4"},
        {"source":"rtl_tcp","host":"rtl.local","port":1235,"low":1000,"high":30000000,"offset":125000000,
         "gain_tenths":197,"ppm":-3,"rate":250000,"session_seconds":20},
        {"source":"rtl_tcp","host":"native.local","low":1000,"high":30000000},
        {"source":"usb","host":"serial:123","low":1000,"high":15000000,"direct":2,"gain_tenths":null},
        {"source":"usb","host":"serial:dongle","low":1000,"high":30000000,"hf_verified":true},
        {"source":"usb","host":"serial:bad","direct":2,"offset":125000000},
        {"source":"rtl_tcp","host":"bad.local","rate":500000},
        {"source":"kiwi","host":"bad.example.net","low":2000000,"high":1000000},
        {"source":"kiwi","host":"secret.example.org","password":"not allowed"},
        {"source":"kiwi","host":"off.example.org","enabled":false},
        {"source":"kiwi","host":"other.local","id":"loop-iq"},
        {"source":"unknown","host":"elsewhere"},
        null
    ])");
    const auto rows = load_profiles(path);
    require(rows.size() == 7, "malformed, disabled, duplicate or credential-bearing profile accepted");
    require(rows[0].source == Source::Kiwi && rows[0].port == 8073 && rows[0].id == "kiwi:kiwi.local:8073" &&
            rows[0].lat == 0 && rows[0].lon == 100 && rows[0].favorite && rows[0].region == "AS", "Kiwi profile defaults");
    require(rows[1].source == Source::KiwiIQ && rows[1].id == "loop-iq" && rows[1].port == 8074 && rows[1].host == "::1" &&
            rows[2].source == Source::Spy && !rows[2].public_directory && rows[2].port == 5555, "manual network endpoints");
    require(rows[3].source == Source::RtlTcp && rows[3].hf_verified && rows[3].offset == 125000000 &&
            rows[3].rtl.rate == 250000 && rows[3].rtl.gain_tenths == 197 && rows[3].rtl.ppm == -3 &&
            rows[3].session_seconds == 20 && rows[3].low == 1000, "upconverter profile altered RF range or lost options");
    require(!rows[4].hf_verified && rows[4].port == 1234 && !rows[4].rtl.gain_tenths, "assumed HF for an unknown remote tuner");
    require(rows[5].id == "usb:serial:123" && rows[5].source == Source::Usb && !rows[5].available &&
            rows[5].hf_verified && rows[5].rtl.direct == 2 && !rows[5].rtl.gain_tenths && rows[6].hf_verified,
            "USB profile is not an attached device or lost its configured HF path");
    write(path, R"([
        {"source":"usb","host":"serial:rx","grid":"FN42"},
        {"source":"kiwi","host":"shack.local","grid":"IO91","allow_hunt":true,"itu_region":1},
        {"source":"kiwi","host":"bad.local","grid":"ZZ99"},
        {"source":"kiwi","host":"ambiguous.local","grid":"FN42","lat":42,"lon":-71},
        {"source":"kiwi","host":"badregion.local","itu_region":4}
    ])");
    auto locations = load_profiles(path);
    require(locations.size() == 2 && locations[0].lat == 42.5 && locations[0].lon == -71 &&
            !locations[0].allow_hunt && locations[1].allow_hunt && locations[1].itu_region == 1,
            "antenna grid conversion or receiver scanning policy");
    write(path, "[{\"source\":\"kiwi\",\"host\":\"rx.example.org\"}");
    require(load_profiles(path).empty(), "accepted a partial profile file");
}

void usb() {
    require(discover_usb().empty(), "reported a nonexistent device");
    device_descriptions = {"0: Fixture (serial:123)", "1: Fixture (serial:dup)", "2: Fixture (serial:dup)", "3: Fixture"};
    const auto rows = discover_usb();
    require(rows.size() == 4 && rows[0].source == Source::Usb && rows[0].available && !rows[0].hf_verified &&
            rows[0].host == "serial:123" && rows[0].id == "usb:serial:123", "unique numeric serial or default USB HF path");
    require(rows[1].host == "1" && rows[2].host == "2" && rows[1].id != rows[2].id &&
            rows[1].name.find("ambiguous serial") != std::string::npos && rows[3].host == "3", "unsafe USB profile association");
    device_descriptions = {"0: Other", "1: Fixture (serial:123)"};
    require(discover_usb()[1].id == rows[0].id, "USB identity followed enumeration order");
    device_descriptions = {"0: Fixture (serial:123)", "1: RTL (serial unavailable: permission denied; check USB device permissions)",
                           "2: RTL (serial unavailable: device busy (another application or kernel driver))",
                           "3: RTL (serial unavailable: dongle disconnected)"};
    const auto denied = discover_usb();
    require(denied[0].host == "0" && denied[0].available, "unreadable peer prevented manual index selection");
    require(!denied[1].available && !denied[2].available && !denied[3].available &&
            denied[1].name.find("permission denied") != std::string::npos && denied[2].name.find("busy") != std::string::npos &&
            denied[3].name.find("disconnected") != std::string::npos, "USB failures lost availability distinctions");
}
} // namespace

std::vector<std::string> zdx::rtl_devices() { return device_descriptions; }

int main() {
    {
        TempDirectory kiwi_dir;
        kiwi_directory(kiwi_dir.path / "kiwi.json");
    }
    eligibility();
    TempDirectory dir;
    offline_cache(dir.path / "cache.json");
    profiles(dir.path / "profiles.json");
    usb();
}
