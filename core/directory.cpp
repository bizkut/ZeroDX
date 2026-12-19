#include "core/discovery.hpp"
#include "core/station.hpp"
#include "core/rtl_usb.hpp"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <json.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace zdx {
namespace {
constexpr size_t max_bytes = 2 * 1024 * 1024;
constexpr int64_t max_rf = std::numeric_limits<uint32_t>::max();
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

Json read_json(std::string_view text) {
    if (text.empty() || text.size() > max_bytes) throw std::invalid_argument("invalid directory JSON size");
    std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new(), json_tokener_free);
    if (!parser) throw std::bad_alloc();
    json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    Json value(json_tokener_parse_ex(parser.get(), text.data(), static_cast<int>(text.size())), json_object_put);
    if (!value || json_tokener_get_error(parser.get()) != json_tokener_success ||
        text.substr(json_tokener_get_parse_end(parser.get())).find_first_not_of(" \t\r\n") != text.npos)
        throw std::invalid_argument("malformed directory JSON");
    return value;
}

std::string read_file(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return {};
    std::ifstream input(path, std::ios::binary);
    std::string text;
    std::array<char, 8192> chunk;
    while (input) {
        input.read(chunk.data(), chunk.size());
        const auto size = static_cast<size_t>(input.gcount());
        if (size > max_bytes - text.size()) return {};
        text.append(chunk.data(), size);
    }
    if (!input.eof() || input.bad()) return {};
    return text;
}

json_object* field(json_object* obj, const char* key) {
    json_object* member = nullptr;
    json_object_object_get_ex(obj, key, &member);
    return member;
}

bool present(json_object* obj, const char* key) {
    json_object* member = nullptr;
    return json_object_object_get_ex(obj, key, &member);
}

std::optional<int64_t> integer(json_object* value, int64_t low, int64_t high) {
    if (!json_object_is_type(value, json_type_int)) return {};
    const auto n = json_object_get_int64(value);
    if (n < low || n > high) return {};
    return n;
}

std::optional<bool> boolean(json_object* value) {
    if (!json_object_is_type(value, json_type_boolean)) return {};
    return json_object_get_boolean(value) != 0;
}

bool plain(std::string_view value, size_t limit = 255) {
    return value.size() <= limit && std::ranges::none_of(value, [](unsigned char c) { return c < 32 || c == 127; });
}

std::string_view string(json_object* obj, const char* key) {
    auto* value = field(obj, key);
    if (!json_object_is_type(value, json_type_string)) return {};
    std::string_view result(json_object_get_string(value), json_object_get_string_len(value));
    return plain(result) ? result : std::string_view{};
}

std::optional<double> coordinate(json_object* obj, const char* key, double limit) {
    auto* value = field(obj, key);
    if (!json_object_is_type(value, json_type_double) && !json_object_is_type(value, json_type_int)) return {};
    auto number = json_object_get_double(value);
    if (!std::isfinite(number) || std::abs(number) > limit) return {};
    return number;
}

bool alpha(char c) { return c >= 'a' && c <= 'z'; }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool alnum(char c) { return alpha(c) || digit(c); }

std::string endpoint(std::string_view input, bool public_only) {
    if (input.empty() || !plain(input)) return {};
    if (input.starts_with('[') && input.ends_with(']')) {
        if (input.find(':') == input.npos) return {};
        input = input.substr(1, input.size() - 2);
    }
    std::string host(input);
    for (auto& c : host) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    in6_addr v6{};
    if (inet_pton(AF_INET6, host.c_str(), &v6) == 1) {
        const auto* p = v6.s6_addr;
        if (public_only && ((p[0] & 0xe0) != 0x20 || (p[0] == 0x20 && p[1] == 0x02) ||
            (p[0] == 0x20 && p[1] == 0x01 && (p[2] <= 1 || (p[2] == 0x0d && p[3] == 0xb8))) ||
            (p[0] == 0x3f && p[1] == 0xff))) return {};
        std::array<char, INET6_ADDRSTRLEN> formatted{};
        return inet_ntop(AF_INET6, &v6, formatted.data(), formatted.size()) ? formatted.data() : std::string{};
    }
    in_addr v4{};
    if (inet_pton(AF_INET, host.c_str(), &v4) == 1) {
        const auto n = ntohl(v4.s_addr);
        const auto a = n >> 24, b = (n >> 16) & 255, c = (n >> 8) & 255;
        if (public_only && (a == 0 || a == 10 || a == 127 || a >= 224 ||
            (a == 100 && b >= 64 && b < 128) || (a == 169 && b == 254) ||
            (a == 172 && b >= 16 && b < 32) || (a == 192 && (b == 168 || (b == 0 && (c == 0 || c == 2)))) ||
            (a == 192 && b == 88 && c == 99) || (a == 198 && (b == 18 || b == 19 || (b == 51 && c == 100))) ||
            (a == 203 && b == 0 && c == 113))) return {};
        return host;
    }
    if (host.ends_with('.')) host.pop_back();
    // inet_aton catches noncanonical numeric aliases that getaddrinfo might otherwise interpret as IPs.
    if (host.empty() || host.size() > 253 || inet_aton(host.c_str(), &v4)) return {};
    std::string_view labels(host);
    bool qualified = false;
    for (;;) {
        const auto dot = labels.find('.');
        const auto label = labels.substr(0, dot);
        if (label.empty() || label.size() > 63 || !alnum(label.front()) || !alnum(label.back()) ||
            !std::ranges::all_of(label, [](char c) { return alnum(c) || c == '-'; })) return {};
        if (dot == labels.npos) break;
        qualified = true;
        labels.remove_prefix(dot + 1);
    }
    constexpr std::string_view private_suffixes[]{"arpa", "corp", "example", "home", "internal", "invalid", "lan",
        "local", "localdomain", "localhost", "onion", "test"};
    if (public_only && (!qualified || !alpha(labels.front()) ||
        std::ranges::find(private_suffixes, labels) != std::end(private_suffixes))) return {};
    return host;
}

std::string identity(std::string_view source, const Receiver& row) {
    std::string id(source);
    id += ':';
    if (row.host.find(':') != row.host.npos && row.port) id += '[' + row.host + ']';
    else id += row.host;
    if (row.port) id += ':' + std::to_string(row.port);
    return id;
}

// Directory text shown on a 320 px screen: the font is ASCII, so accented
// Latin letters (U+00C0-U+017F) become their base letter and anything else
// (emoji, other scripts) a space; runs of spaces collapsed, trimmed.
std::string ascii(std::string_view text, size_t limit = 80) {
    static constexpr std::string_view latin1 = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    static constexpr std::string_view extended = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlL"
                                                 "lLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    static_assert(latin1.size() == 64 && extended.size() == 128);
    std::string out;
    for (size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        char ch = ' ';
        size_t length = 1;
        if (c >= 32 && c < 127) ch = char(c);
        else if ((c & 0xE0) == 0xC0 && i + 1 < text.size() && (static_cast<unsigned char>(text[i + 1]) & 0xC0) == 0x80) {
            const unsigned cp = (c & 0x1Fu) << 6 | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
            length = 2;
            if (cp >= 0xC0 && cp < 0x100) ch = latin1[cp - 0xC0];
            else if (cp >= 0x100 && cp < 0x180) ch = extended[cp - 0x100];
        } else if (c >= 0xC0) {
            // Other sequences: skip the lead byte and its continuation bytes.
            while (i + length < text.size() && (static_cast<unsigned char>(text[i + length]) & 0xC0) == 0x80) ++length;
        }
        i += length;
        if (ch == ' ' && (out.empty() || out.back() == ' ')) continue;
        out += ch;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() > limit) out.resize(limit);
    return out;
}

std::vector<Receiver> airspy_rows(json_object* feed, json_object* cache_rows = nullptr) {
    auto* list = field(feed, "servers");
    if (!json_object_is_type(list, json_type_array)) throw std::invalid_argument("Airspy feed has no servers array");
    std::vector<Receiver> rows;
    std::unordered_set<std::string> ids;
    bool valid_status = false;
    for (size_t i = 0, count = json_object_array_length(list); i < count; ++i) {
        auto* item = json_object_array_get_idx(list, i);
        const auto online = boolean(field(item, "online"));
        const auto registered = boolean(field(item, "registered"));
        const auto clients = integer(field(item, "currentClientCount"), 0, INT_MAX);
        const auto limit = integer(field(item, "maxClients"), 0, INT_MAX);
        if (!online || !registered || !clients || !limit) continue;
        if (!*online || !*registered || *clients >= *limit) { valid_status = true; continue; }
        const auto port = integer(field(item, "streamingPort"), 1, 65535);
        const auto low = integer(field(item, "minimumFrequency"), 0, max_rf);
        const auto high = integer(field(item, "maximumFrequency"), 1, max_rf);
        const auto host = string(item, "streamingHost");
        if (!port || !low || !high || *low >= *high || host.empty()) continue;
        valid_status = true;
        Receiver row;
        row.source = Source::Spy;
        row.public_directory = true;
        row.host = endpoint(host, true);
        if (row.host.empty()) continue;
        row.port = static_cast<int>(*port);
        row.id = identity("spy", row);
        row.name = ascii(string(item, "ownerName"));
        if (row.name.empty()) row.name = row.host;
        row.low = *low;
        row.high = *high;
        row.advertised_low = *low;
        row.advertised_high = *high;
        row.capacity = static_cast<int>(*limit - *clients);
        row.idle = *clients == 0;
        row.session_seconds = static_cast<int>(integer(field(item, "maxSessionDuration"), 0, INT_MAX).value_or(0));
        row.center = integer(field(item, "currentCenterFrequency"), 0, max_rf).value_or(0);
        const auto displayed = integer(field(item, "maximumDisplayedBandwidth"), 0, max_rf).value_or(0);
        row.bandwidth = integer(field(item, "maximumStreamedBandwidth"), 0, max_rf).value_or(0);
        row.can_control = boolean(field(item, "fullControlAllowed"));
        if (!row.can_control.value_or(false)) {
            if (!row.center || !displayed) continue;
            row.low = std::max(row.low, row.center - displayed / 2);
            row.high = std::min(row.high, row.center + displayed / 2);
            if (row.low >= row.high) continue;
        }
        row.device = string(item, "deviceType");
        row.antenna = ascii(string(item, "antennaType"));
        auto* location = field(item, "antennaLocation");
        const auto lat = coordinate(location, "lat", 90), lon = coordinate(location, "long", 180);
        if (lat && lon && (*lat != 0 || *lon != 0)) { row.lat = lat; row.lon = lon; }
        if (!ids.insert(row.id).second) continue;
        if (cache_rows) {
            auto* saved = json_object_new_object();
            json_object_array_add(cache_rows, saved);
            // Cache only the fields consumed here, never the directory's owner email or client list.
            for (const auto* key : {"online", "registered", "currentClientCount", "maxClients", "streamingPort",
                                    "minimumFrequency", "maximumFrequency", "maxSessionDuration", "currentCenterFrequency",
                                    "maximumDisplayedBandwidth", "maximumStreamedBandwidth", "fullControlAllowed"}) {
                auto* value = field(item, key);
                if (json_object_is_type(value, json_type_int) || json_object_is_type(value, json_type_boolean))
                    json_object_object_add(saved, key, json_object_get(value));
            }
            json_object_object_add(saved, "streamingHost", json_object_new_string(row.host.c_str()));
            json_object_object_add(saved, "ownerName", json_object_new_string(row.name.c_str()));
            json_object_object_add(saved, "antennaType", json_object_new_string(row.antenna.c_str()));
            json_object_object_add(saved, "deviceType", json_object_new_string(row.device.c_str()));
            if (row.lat && row.lon) {
                auto* coords = json_object_new_object();
                json_object_object_add(coords, "lat", json_object_new_double(*row.lat));
                json_object_object_add(coords, "long", json_object_new_double(*row.lon));
                json_object_object_add(saved, "antennaLocation", coords);
            }
        }
        rows.push_back(std::move(row));
    }
    if (!valid_status && json_object_array_length(list)) throw std::invalid_argument("Airspy feed has no valid server status");
    return rows;
}

std::optional<int64_t> number(std::string_view text, int64_t low, int64_t high) {
    if (text.empty()) return {};
    int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < low || value > high) return {};
    return value;
}

// One KiwiSDR list entry; every value is a string in the published list.
std::optional<Receiver> kiwi_row(json_object* item) {
    if (string(item, "status") != "active" || string(item, "offline") != "no") return {};
    const auto users = number(string(item, "users"), 0, 64), slots = number(string(item, "users_max"), 1, 64);
    if (!users || !slots || *users >= *slots) return {};
    // url: http://host[:port][/]; Kiwi web/stream ports are plain HTTP.
    auto url = string(item, "url");
    if (!url.starts_with("http://")) return {};
    url.remove_prefix(7);
    if (url.ends_with('/')) url.remove_suffix(1);
    Receiver row;
    row.source = Source::Kiwi;
    row.public_directory = true;
    row.port = 8073;
    const auto colon = url.rfind(':');
    if (colon != url.npos && url.find(']', colon) == url.npos) {
        const auto port = number(url.substr(colon + 1), 1, 65535);
        if (!port) return {};
        row.port = int(*port);
        url = url.substr(0, colon);
    }
    row.host = endpoint(url, true);
    if (row.host.empty()) return {};
    row.id = identity("kiwi", row);
    const auto bands = string(item, "bands");
    const auto dash = bands.find('-');
    const auto low = number(bands.substr(0, dash), 0, 30000000);
    const auto high = dash == bands.npos ? std::nullopt : number(bands.substr(dash + 1), 1, 100000000);
    if (!low || !high || *low >= *high) return {};
    row.low = *low;
    row.high = std::min<int64_t>(*high, 30000000);
    if (row.low >= row.high) return {};
    row.capacity = int(*slots - *users);
    row.idle = *users == 0;
    row.device = "KiwiSDR";
    row.name = ascii(string(item, "name"));
    if (row.name.empty()) row.name = ascii(string(item, "loc"));
    if (row.name.empty()) row.name = row.host;
    row.antenna = ascii(string(item, "antenna"));
    // gps: "(lat, lon)"; (0, 0) means no position configured.
    double lat = 0, lon = 0;
    const std::string gps(string(item, "gps"));
    if (std::sscanf(gps.c_str(), "(%lf,%lf)", &lat, &lon) == 2 && std::isfinite(lat) && std::isfinite(lon) &&
        std::abs(lat) <= 90 && std::abs(lon) <= 180 && (lat != 0 || lon != 0)) {
        row.lat = lat;
        row.lon = lon;
    }
    return row;
}

std::vector<Receiver> kiwi_rows(json_object* list, json_object* cache_rows = nullptr) {
    if (!json_object_is_type(list, json_type_array)) throw std::invalid_argument("KiwiSDR list is not an array");
    std::vector<Receiver> rows;
    std::unordered_set<std::string> ids;
    for (size_t i = 0, count = json_object_array_length(list); i < count; ++i) {
        auto* item = json_object_array_get_idx(list, i);
        if (!json_object_is_type(item, json_type_object)) continue;
        auto row = kiwi_row(item);
        if (!row || !ids.insert(row->id).second) continue;
        if (cache_rows) {
            // Only the fields consumed above.
            auto* saved = json_object_new_object();
            json_object_array_add(cache_rows, saved);
            for (const auto* key : {"status", "offline", "users", "users_max", "bands", "gps"})
                json_object_object_add(saved, key, json_object_new_string(std::string(string(item, key)).c_str()));
            json_object_object_add(saved, "name", json_object_new_string(row->name.c_str()));
            json_object_object_add(saved, "antenna", json_object_new_string(row->antenna.c_str()));
            const auto url = "http://" + (row->host.find(':') != std::string::npos ? '[' + row->host + ']' : row->host) +
                             ':' + std::to_string(row->port);
            json_object_object_add(saved, "url", json_object_new_string(url.c_str()));
        }
        rows.push_back(std::move(*row));
    }
    return rows;
}

// The JSON array inside the published script. JavaScript allows the comma
// the list ends with ("},\n]"); JSON does not, so that one is dropped.
std::string kiwi_array(std::string_view script) {
    const auto start = script.find('['), end = script.rfind(']');
    if (start == script.npos || end == script.npos || end < start) throw std::invalid_argument("KiwiSDR list has no array");
    std::string array(script.substr(start, end - start + 1));
    auto last = array.find_last_not_of(" \t\r\n", array.size() - 2);
    if (last != std::string::npos && last > 0 && array[last] == ',') array.erase(last, 1);
    return array;
}

struct Download {
    std::string body;
    std::stop_token stop;
    bool too_large = false;
};

size_t append(char* data, size_t size, size_t count, void* ctx) noexcept {
    auto& download = *static_cast<Download*>(ctx);
    const auto bytes = size * count; // libcurl uses size == 1 for HTTP response bodies.
    if (bytes > max_bytes - download.body.size()) { download.too_large = true; return 0; }
    if (download.stop.stop_requested()) return 0;
    try { download.body.append(data, bytes); } catch (const std::bad_alloc&) { return 0; }
    return bytes;
}

std::string fetch(const char* url, const std::string& what, std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error(what + " refresh cancelled");
    static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (init != CURLE_OK || !(curl_version_info(CURLVERSION_NOW)->features & CURL_VERSION_ASYNCHDNS))
        throw std::runtime_error(what + " refresh requires curl with asynchronous DNS");
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) throw std::runtime_error("cannot initialize " + what + " download");
    Download download{{}, stop};
    curl_easy_setopt(curl.get(), CURLOPT_URL, url);
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "ZeroDX");
    curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 6500L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 3000L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(max_bytes));
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, append);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &download);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION,
        +[](void* ctx, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
            return static_cast<Download*>(ctx)->stop.stop_requested();
        });
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &download);
    const auto rc = curl_easy_perform(curl.get());
    if (stop.stop_requested()) throw std::runtime_error(what + " refresh cancelled");
    if (download.too_large || rc == CURLE_FILESIZE_EXCEEDED) throw std::runtime_error(what + " feed too large");
    if (rc != CURLE_OK) throw std::runtime_error(what + " refresh: " + curl_easy_strerror(rc));
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status < 200 || status >= 300) throw std::runtime_error(what + " refresh: HTTP " + std::to_string(status));
    return std::move(download.body);
}

void save_cache(const std::filesystem::path& path, json_object* cache) {
    if (path.empty()) return;
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return;
    auto temporary = path.string() + ".XXXXXX";
    const auto fd = mkstemp(temporary.data());
    if (fd < 0) return;
    if (auto* out = fdopen(fd, "wb")) {
        size_t size = 0;
        const auto* text = json_object_to_json_string_length(cache, JSON_C_TO_STRING_PLAIN, &size);
        const bool written = text && size <= max_bytes && std::fwrite(text, 1, size, out) == size;
        if (std::fclose(out) == 0 && written && std::rename(temporary.c_str(), path.c_str()) == 0) return;
    } else {
        close(fd);
    }
    std::remove(temporary.c_str());
}

std::optional<uint32_t> index_of(std::string_view value) {
    uint32_t index;
    if (value.empty()) return {};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), index);
    if (error != std::errc{} || end != value.data() + value.size()) return {};
    return index;
}

std::string usb_selector(std::string_view value) {
    if (!plain(value, 262) || value.empty()) return {};
    if (auto index = index_of(value)) return std::to_string(*index);
    if (value.starts_with("serial:")) return value.size() > 7 ? std::string(value) : std::string{};
    if (std::ranges::all_of(value, digit) || value.front() == '-') return {};
    return "serial:" + std::string(value);
}

std::optional<Receiver> profile(json_object* item) {
    if (!json_object_is_type(item, json_type_object) || present(item, "password")) return {};
    Receiver row;
    const auto type = string(item, "source");
    if (type == "kiwi") { row.source = Source::Kiwi; row.port = 8073; }
    else if (type == "kiwi-iq") { row.source = Source::KiwiIQ; row.port = 8073; }
    else if (type == "spy") { row.source = Source::Spy; row.port = 5555; }
    else if (type == "rtl_tcp") { row.source = Source::RtlTcp; row.port = 1234; }
    else if (type == "usb") row.source = Source::Usb;
    else return {};
    row.host = row.source == Source::Usb ? usb_selector(string(item, "host")) : endpoint(string(item, "host"), false);
    if (row.host.empty()) return {};
    auto number = [&](const char* key, auto& result, int64_t lo, int64_t hi) {
        if (!present(item, key)) return true;
        const auto n = integer(field(item, key), lo, hi);
        if (!n) return false;
        result = static_cast<std::remove_reference_t<decltype(result)>>(*n);
        return true;
    };
    auto flag = [&](const char* key, bool& result) {
        if (!present(item, key)) return true;
        const auto value = boolean(field(item, key));
        if (!value) return false;
        result = *value;
        return true;
    };
    const auto rf_limit = (row.source == Source::Kiwi || row.source == Source::KiwiIQ) ? 30000000 : max_rf;
    if (!number("port", row.port, row.port ? 1 : 0, row.port ? 65535 : 0) ||
        !number("low", row.low, 0, rf_limit) || !number("high", row.high, 1, rf_limit) || row.low >= row.high ||
        !number("capacity", row.capacity, 1, INT_MAX) || !number("session_seconds", row.session_seconds, 0, INT_MAX) ||
        !flag("enabled", row.available) || !flag("favorite", row.favorite) || !row.available) return {};
    const auto host = std::string_view(row.host);
    row.id = string(item, "id");
    if (row.id.empty()) row.id = identity(type, row);
    row.name = string(item, "name");
    if (row.name.empty()) row.name = host;
    row.lat = coordinate(item, "lat", 90);
    row.lon = coordinate(item, "lon", 180);
    if (!number("itu_region", row.itu_region, 1, 3) || !flag("allow_hunt", row.allow_hunt)) return {};
    if (present(item, "grid")) {
        const auto center = maidenhead(string(item, "grid"));
        if (!center || present(item, "lat") || present(item, "lon")) return {};
        row.lat = center->lat;
        row.lon = center->lon;
    }
    row.antenna = string(item, "antenna");
    row.region = string(item, "region");
    if (row.source == Source::Usb || row.source == Source::RtlTcp) {
        if (!number("rate", row.rtl.rate, 225001, 3072000) || (row.rtl.rate > 300000 && row.rtl.rate <= 900000) ||
            !number("ppm", row.rtl.ppm, -1000, 1000) || !number("direct", row.rtl.direct, 0, 2) ||
            !number("offset", row.offset, 0, 1000000000) || row.high + row.offset > max_rf) return {};
        if (present(item, "gain_tenths") && field(item, "gain_tenths")) {
            int gain;
            if (!number("gain_tenths", gain, -100, 1000)) return {};
            row.rtl.gain_tenths = gain;
        }
        if (row.rtl.direct && (row.rtl.gain_tenths || row.offset)) return {};
        const bool configured_range = present(item, "low") && present(item, "high");
        row.hf_verified = row.rtl.direct || row.offset;
        if (!flag("hf_verified", row.hf_verified)) return {};
        row.hf_verified = configured_range && row.hf_verified;
    }
    // A saved USB selector is not proof that that device is attached (or unique).
    if (row.source == Source::Usb) row.available = false;
    return row;
}
} // namespace

std::vector<Receiver> parse_airspy(std::string_view json) {
    const auto root = read_json(json);
    return airspy_rows(root.get());
}

std::vector<Receiver> parse_kiwi(std::string_view script) {
    const auto root = read_json(kiwi_array(script));
    return kiwi_rows(root.get());
}

Directory refresh_kiwi(const std::filesystem::path& cache, std::stop_token stop) {
    Directory result;
    // HTTPS mirror first; the original plain-HTTP list only as a fallback.
    for (const char* url : {"https://rx.skywavelinux.com/kiwisdr_com.js", "http://rx.linkfanel.net/kiwisdr_com.js"}) {
        try {
            const auto root = read_json(kiwi_array(fetch(url, "KiwiSDR", stop)));
            Json snapshot(cache.empty() ? nullptr : json_object_new_object(), json_object_put);
            json_object* rows = nullptr;
            if (snapshot) {
                rows = json_object_new_array();
                json_object_object_add(snapshot.get(), "receivers", rows);
            }
            auto entries = kiwi_rows(root.get(), rows);
            if (stop.stop_requested()) throw std::runtime_error("KiwiSDR refresh cancelled");
            result.entries = std::move(entries);
            result.error.clear();
            result.refreshed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            if (snapshot) {
                json_object_object_add(snapshot.get(), "refreshed", json_object_new_int64(result.refreshed));
                save_cache(cache, snapshot.get());
            }
            return result;
        } catch (const std::invalid_argument& error) {
            if (result.error.empty()) result.error = error.what();
        } catch (const std::runtime_error& error) {
            if (result.error.empty()) result.error = error.what();
        }
        if (stop.stop_requested()) break;
    }
    if (cache.empty()) return result;
    const auto cached = read_file(cache);
    if (!cached.empty()) try {
        const auto root = read_json(cached);
        if (const auto stamp = integer(field(root.get(), "refreshed"), 1, INT64_MAX)) {
            result.entries = kiwi_rows(field(root.get(), "receivers"));
            result.refreshed = *stamp;
            for (auto& entry : result.entries) entry.available = false;
        }
    } catch (const std::invalid_argument&) { /* Never replace the refresh error with an unusable cache. */ }
    return result;
}

Directory refresh_airspy(const std::filesystem::path& cache, std::stop_token stop) {
    Directory result;
    try {
        const auto root = read_json(fetch("https://airspy.com/directory/status.json", "Airspy", stop));
        Json snapshot(cache.empty() ? nullptr : json_object_new_object(), json_object_put);
        json_object* rows = nullptr;
        if (snapshot) {
            rows = json_object_new_array();
            json_object_object_add(snapshot.get(), "servers", rows);
        }
        auto entries = airspy_rows(root.get(), rows);
        if (stop.stop_requested()) throw std::runtime_error("Airspy refresh cancelled");
        result.entries = std::move(entries);
        result.refreshed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (snapshot) {
            json_object_object_add(snapshot.get(), "refreshed", json_object_new_int64(result.refreshed));
            save_cache(cache, snapshot.get());
        }
        return result;
    } catch (const std::invalid_argument& error) {
        result.error = error.what();
    } catch (const std::runtime_error& error) {
        result.error = error.what();
    }
    if (cache.empty()) return result;
    const auto cached = read_file(cache);
    if (!cached.empty()) try {
        const auto root = read_json(cached);
        if (const auto stamp = integer(field(root.get(), "refreshed"), 1, INT64_MAX)) {
            result.entries = airspy_rows(root.get());
            result.refreshed = *stamp;
            for (auto& entry : result.entries) entry.available = false;
        }
    } catch (const std::invalid_argument&) { /* Never replace the refresh error with an unusable cache. */ }
    return result;
}

std::vector<Receiver> load_profiles(const std::filesystem::path& file) {
    const auto text = read_file(file);
    if (text.empty()) return {};
    try {
        const auto root = read_json(text);
        if (!json_object_is_type(root.get(), json_type_array)) return {};
        std::vector<Receiver> profiles;
        std::unordered_set<std::string> ids;
        for (size_t i = 0, count = json_object_array_length(root.get()); i < count; ++i)
            if (auto row = profile(json_object_array_get_idx(root.get(), i)); row && ids.insert(row->id).second)
                profiles.push_back(std::move(*row));
        return profiles;
    } catch (const std::invalid_argument&) {
        return {};
    }
}

std::vector<Receiver> discover_usb() {
    const auto devices = rtl_devices();
    constexpr std::string_view serial_mark = " (serial:", unreadable_mark = " (serial unavailable: ";
    std::unordered_map<std::string_view, unsigned> counts;
    std::vector<Receiver> rows;
    rows.reserve(devices.size());
    bool unreadable = false;
    for (std::string_view description : devices) {
        const auto colon = description.find(": ");
        const auto index = index_of(description.substr(0, colon));
        if (!index || colon == description.npos) { unreadable = true; continue; }
        Receiver row;
        row.source = Source::Usb;
        row.host = std::to_string(*index);
        row.hf_verified = false;
        // An unconfigured RTL dongle tunes VHF/UHF natively (R820T/R828D);
        // HF still needs a saved profile with direct sampling or an upconverter.
        row.low = 24'000'000;
        row.high = 1'766'000'000;
        row.name = plain(description, 512) ? description : "RTL-SDR " + row.host;
        const auto marker = description.find(serial_mark, colon + 2);
        const auto reason = description.find(unreadable_mark, colon + 2);
        if (marker != description.npos && description.ends_with(')')) {
            const auto serial = description.substr(marker + serial_mark.size(), description.size() - marker - serial_mark.size() - 1);
            if (!serial.empty()) ++counts[serial];
        } else if (reason != description.npos) {
            // receive_usb cannot prove any serial unique when a descriptor is unreadable.
            unreadable = true;
            const auto problem = description.substr(reason + unreadable_mark.size());
            row.available = !problem.starts_with("permission denied") && !problem.starts_with("device busy") &&
                            !problem.starts_with("dongle disconnected");
        }
        rows.push_back(std::move(row));
    }
    for (auto& row : rows) {
        const auto marker = row.name.find(serial_mark);
        if (marker != row.name.npos && row.name.ends_with(')')) {
            const auto serial = std::string_view(row.name).substr(marker + serial_mark.size(), row.name.size() - marker - serial_mark.size() - 1);
            if (const auto match = counts.find(serial); match != counts.end()) {
                if (match->second != 1) row.name += " [ambiguous serial; select index]";
                else if (!unreadable && plain(serial)) row.host = "serial:" + std::string(serial);
            }
        }
        row.id = identity("usb", row);
    }
    return rows;
}
} // namespace zdx
