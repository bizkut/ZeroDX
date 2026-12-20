#include "core/schedule.hpp"

#include <json.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <tuple>

namespace zdx {
namespace {
constexpr int seconds_per_day = 86400;
constexpr int minutes_per_day = 1440;
constexpr int all_weekdays = 0x7f;
constexpr std::size_t max_bytes = 2 * 1024 * 1024;
constexpr std::size_t max_catalogs = 32;
constexpr std::size_t max_rows = 16384;

constexpr int64_t epoch_day(int y, unsigned m, unsigned d) {
    using namespace std::chrono;
    return sys_days(year(y) / month(m) / day(d)).time_since_epoch().count();
}
constexpr int64_t reviewed = epoch_day(2026, 12, 18) * seconds_per_day;

// NCDXF/IARU nominal slots, not the current on-air status:
// https://www.ncdxf.org/beacon/beaconlocations.html
// https://www.ncdxf.org/beacon/
// https://ncdxf.org/beacon/QSTpart3.pdf (Table 1 for the UTC cycle anchor)
constexpr std::array beacon_hz{14100000, 18110000, 21150000, 24930000, 28200000};
constexpr std::array beacon_calls{
    "4U1UN", "VE8AT", "W6WX", "KH6RS", "ZL6B", "VK6RBP", "JA2IGY", "RR9O", "VR2B",
    "4S7B", "ZS6DN", "5Z4B", "4X6TU", "OH2B", "CS3B", "LU4AA", "OA4B", "YV5B"
};
constexpr std::string_view beacon_service = "NCDXF beacon";

constexpr int positive_mod(int64_t value, int modulus) {
    const int remainder = static_cast<int>(value % modulus);
    return remainder < 0 ? remainder + modulus : remainder;
}

using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

std::string read_file(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary);
    std::string text;
    std::array<char, 8192> chunk;
    while (input.read(chunk.data(), chunk.size()) || input.gcount() != 0) {
        const auto size = static_cast<std::size_t>(input.gcount());
        if (size > max_bytes - text.size()) throw std::invalid_argument("file exceeds 2 MiB");
        text.append(chunk.data(), size);
    }
    if (input.bad() || !input.eof()) throw std::invalid_argument("cannot read file");
    return text;
}

Json parse(std::string_view text) {
    std::unique_ptr<json_tokener, decltype(&json_tokener_free)> tokener(json_tokener_new_ex(8), json_tokener_free);
    if (!tokener) throw std::bad_alloc();
    json_tokener_set_flags(tokener.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    Json result(json_tokener_parse_ex(tokener.get(), text.data(), static_cast<int>(text.size())), json_object_put);
    if (!result || json_tokener_get_error(tokener.get()) != json_tokener_success ||
        text.substr(json_tokener_get_parse_end(tokener.get())).find_first_not_of(" \t\r\n") != text.npos)
        throw std::invalid_argument("malformed JSON");
    return result;
}

// json-c silently overwrites duplicate fields and stores keys as C strings. Once the
// schema has been validated, each colon outside a string must be one of its fields.
void check_keys(std::string_view text, std::size_t fields) {
    bool in_string = false;
    std::size_t colons = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '"') in_string = !in_string;
        else if (in_string && text[i] == '\\') {
            if (text.substr(i, 6) == "\\u0000") throw std::invalid_argument("embedded NUL");
            ++i;
        } else if (!in_string && text[i] == ':') ++colons;
    }
    if (colons != fields) throw std::invalid_argument("duplicate field");
}

void object_size(json_object* object, int fields) {
    if (!json_object_is_type(object, json_type_object) || json_object_object_length(object) != fields)
        throw std::invalid_argument("unexpected or missing fields");
}

json_object* field(json_object* object, const char* key) {
    json_object* value = nullptr;
    if (!json_object_object_get_ex(object, key, &value)) throw std::invalid_argument(std::string("missing ") + key);
    return value;
}

std::size_t array_size(json_object* value, std::size_t min, std::size_t max, const char* key) {
    if (json_object_is_type(value, json_type_array)) {
        const auto n = json_object_array_length(value);
        if (n >= min && n <= max) return n;
    }
    throw std::invalid_argument(std::string("invalid ") + key + " array size");
}

int integer(json_object* value, int min, int max, const char* key) {
    if (json_object_is_type(value, json_type_int)) {
        const auto n = json_object_get_int64(value);
        if (n >= min && n <= max) return static_cast<int>(n);
    }
    throw std::invalid_argument(std::string("invalid ") + key);
}

std::string_view text_field(json_object* object, const char* key, std::size_t max) {
    auto* value = field(object, key);
    if (json_object_is_type(value, json_type_string)) {
        const std::string_view text(json_object_get_string(value), json_object_get_string_len(value));
        if (text.size() <= max && text.find_first_not_of(' ') != text.npos &&
            std::ranges::none_of(text, [](unsigned char c) { return c < 32 || c == 127; })) return text;
    }
    throw std::invalid_argument(std::string("invalid ") + key);
}

int digits(std::string_view text) {
    int value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return -1;
        value = value * 10 + (c - '0');
    }
    return value;
}

int64_t date(json_object* row, const char* key) {
    using namespace std::chrono;
    const auto text = text_field(row, key, 10);
    if (text.size() == 10 && text[4] == '-' && text[7] == '-') {
        const int y = digits(text.substr(0, 4));
        const int m = digits(text.substr(5, 2));
        const int d = digits(text.substr(8, 2));
        const auto parsed = year(y) / month(static_cast<unsigned>(m)) / day(static_cast<unsigned>(d));
        if (y > 0 && parsed.ok()) return sys_days(parsed).time_since_epoch().count();
    }
    throw std::invalid_argument(std::string("invalid UTC date: ") + key);
}

int minute(json_object* row, const char* key, bool end) {
    const auto text = text_field(row, key, 5);
    if (text.size() == 5 && text[2] == ':') {
        const int hh = digits(text.substr(0, 2));
        const int mm = digits(text.substr(3, 2));
        if (hh >= 0 && hh < 24 && mm >= 0 && mm < 60) return hh * 60 + mm;
        if (end && hh == 24 && mm == 0) return minutes_per_day;
    }
    throw std::invalid_argument(std::string("invalid UTC time: ") + key);
}

// "YYYY-MM-DD" -> epoch day.
int64_t iso_day(std::string_view text) {
    int y = 0, m = 0, d = 0;
    if (text.size() != 10 || text[4] != '-' || text[7] != '-' ||
        std::from_chars(text.data(), text.data() + 4, y).ptr != text.data() + 4 ||
        std::from_chars(text.data() + 5, text.data() + 7, m).ptr != text.data() + 7 ||
        std::from_chars(text.data() + 8, text.data() + 10, d).ptr != text.data() + 10)
        throw std::invalid_argument("bad date");
    const std::chrono::year_month_day date{std::chrono::year(y), std::chrono::month(unsigned(m)), std::chrono::day(unsigned(d))};
    if (!date.ok()) throw std::invalid_argument("bad date");
    return std::chrono::sys_days(date).time_since_epoch().count();
}

int number(std::string_view text, int min, int max) {
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < min || value > max)
        throw std::invalid_argument("bad number");
    return value;
}

std::vector<std::string_view> split(std::string_view line, char separator) {
    std::vector<std::string_view> out;
    for (std::size_t start = 0;;) {
        const auto end = line.find(separator, start);
        out.push_back(line.substr(start, end - start));
        if (end == std::string_view::npos) return out;
        start = end + 1;
    }
}

int weekdays(json_object* row) {
    auto* list = field(row, "weekdays");
    const auto n = array_size(list, 1, 7, "weekdays");
    int mask = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const int bit = 1 << (integer(json_object_array_get_idx(list, i), 1, 7, "weekday") - 1);
        if (mask & bit) throw std::invalid_argument("duplicate weekday");
        mask |= bit;
    }
    return mask;
}
} // namespace

Schedule::Schedule(const std::filesystem::path& root, const std::filesystem::path& bundled) {
    const auto time_signals = [this](const char* station, std::initializer_list<int> frequencies,
                                    int start = 0, int end = minutes_per_day,
                                    int64_t first = std::numeric_limits<int64_t>::min(),
                                    int64_t last = std::numeric_limits<int64_t>::max()) {
        for (int hz : frequencies) rows.push_back({hz, all_weekdays, start, end, first, last, "Time signal", station});
    };
    const auto source = [this](const char* name, const char* version, std::size_t first) {
        catalogs.push_back({name, version, reviewed, static_cast<int>(rows.size() - first)});
        return rows.size();
    };

    // https://www.nist.gov/pml/time-and-frequency-division/time-distribution/radio-station-wwv
    // https://www.nist.gov/pml/time-and-frequency-division/time-distribution/radio-station-wwvh
    // https://www.nist.gov/pml/time-and-frequency-division/time-distribution/radio-station-wwvb
    time_signals("WWV", {2500000, 5000000, 10000000, 15000000, 20000000, 25000000});
    time_signals("WWVH", {2500000, 5000000, 10000000, 15000000});
    time_signals("WWVB", {60000});
    const auto nist_end = source("NIST time stations", "nominal r1", 0);

    // Selected station facts adapted from the BIPM Time Signals 2025 report (CC BY 4.0):
    // https://webtai.bipm.org/ftp/pub/tai/annual-reports/bipm-annual-report/TIMESIGNALS/timesignals_2025.pdf
    // https://www.bipm.org/en/copyright
    // BPM's UTC windows are also in Table 1 of NTSC's 2025 BPM report:
    // https://ntsc.cas.cn/xscbw_/sjplxb/mc/202508/P020250821587994014918.pdf
    time_signals("BPM", {2500000}, 7 * 60 + 30, 60);
    time_signals("BPM", {5000000, 10000000});
    time_signals("BPM", {15000000}, 60, 9 * 60);
    time_signals("RWM", {4996000, 9996000, 14996000});
    time_signals("HLA", {5000000});
    time_signals("DCF77", {77500});
    time_signals("JJY", {40000, 60000});
    const auto bipm_end = source("BIPM time signals", "2025 report", nist_end);

    // NRC publishes the last frequency plan and the June 22 retirement date. Retain
    // the final plan only for historical lookup; the notice is at UTC date resolution.
    // https://nrc.canada.ca/en/certifications-evaluations-standards/canadas-official-time/nrc-shortwave-station-broadcasts-chu
    // https://nrc.canada.ca/en/chu-short-wave-station
    // https://www.arrl.org/news/frequency-change-for-canadian-time-transmission-station-chu
    time_signals("CHU", {3330000, 7850000, 14670000}, 0, minutes_per_day,
                 epoch_day(2009, 1, 1), epoch_day(2026, 6, 22));
    source("NRC CHU (retired)", "final frequency plan", bipm_end);
    catalogs.push_back({"NCDXF/IARU", "nominal slots r1", reviewed, static_cast<int>(beacon_calls.size())});
    // Selected nominal carrier frequencies. No locations or active station
    // claims are inferred from these schedules.
    catalogs.push_back({"NAVTEX B1 slots", "IMO NAVTEX Manual", reviewed, 3});
    const auto marine = rows.size();
    rows.push_back({4583000,all_weekdays,0,1440,0,INT64_MAX,"Marine RTTY","DDK2"});
    rows.push_back({7646000,all_weekdays,0,1440,0,INT64_MAX,"Marine RTTY","DDH7"});
    rows.push_back({10100800,all_weekdays,0,1440,0,INT64_MAX,"Marine RTTY","DDK9"});
    const auto voice = source("DWD Pinneberg", "RTTY 50 Bd", marine);
    for (int hz : {5505000,8957000})
        rows.push_back({hz,all_weekdays,0,1440,epoch_day(2026,9,3),INT64_MAX,"VOLMET","Shannon"});
    source("AirNav Ireland", "GEN 3.5 / 2026-09-03",voice);

    // EiBi shortwave schedule (tools/eibi_data.py; free to copy and distribute):
    // a newer season in the configuration folder replaces the bundled one.
    // Header "# EiBi <season> <from> <until> <updated> <url>", rows
    // "<Hz> <weekday mask> <start min> <end min> <from> <until> <station>".
    // A malformed override is reported and the bundled file is used instead.
    std::filesystem::path override_file = root.empty() ? std::filesystem::path() : root / "eibi.tsv";
    if (std::error_code ec; override_file.empty() || !std::filesystem::is_regular_file(override_file, ec)) override_file.clear();
    for (const auto& eibi : {override_file, bundled}) {
        if (eibi.empty()) continue;
        const auto first = rows.size();
        std::size_t line_number = 0;
        try {
            const auto text = read_file(eibi);
            CatalogInfo info{"EiBi", "", 0, 0};
            for (std::size_t start = 0; start < text.size();) {
                auto end = text.find('\n', start);
                if (end == std::string::npos) end = text.size();
                const std::string_view line(text.data() + start, end - start);
                start = end + 1;
                ++line_number;
                if (line.empty()) continue;
                if (line_number == 1) {
                    const auto head = split(line, ' ');
                    if (head.size() < 6 || head[0] != "#" || head[1] != "EiBi") throw std::invalid_argument("not an EiBi file");
                    info.version = std::string(head[2]);
                    info.updated = iso_day(head[5]) * seconds_per_day;
                    continue;
                }
                const auto f = split(line, '\t');
                if (f.size() != 7 || f[6].empty() || f[6].size() > 128) throw std::invalid_argument("bad row");
                const int begin = number(f[2], 0, minutes_per_day - 1), stop = number(f[3], 1, minutes_per_day);
                const int64_t from = iso_day(f[4]), until = iso_day(f[5]);
                if (begin == stop || from >= until) throw std::invalid_argument("bad row");
                rows.push_back({number(f[0], 1, std::numeric_limits<int>::max()), number(f[1], 1, all_weekdays),
                                begin, stop, from, until, "Broadcast", std::string(f[6])});
            }
            if (line_number < 2) throw std::invalid_argument("no rows");
            info.entries = static_cast<int>(rows.size() - first);
            catalogs.push_back(std::move(info));
            break;
        } catch (const std::invalid_argument& error) {
            rows.resize(first);
            if (!warning.empty()) warning += "; ";
            warning += "Ignoring " + eibi.filename().string() + " line " + std::to_string(line_number) + ": " + error.what();
        }
    }

    const auto file = root / "schedules.json";
    const auto built_in_catalogs = catalogs.size();
    const auto built_in_rows = rows.size();
    std::size_t catalog_number = 0, row_number = 0;
    try {
        std::error_code ec;
        const auto status = root.empty() ? std::filesystem::file_status(std::filesystem::file_type::not_found) :
                                          std::filesystem::status(file, ec);
        if (ec != std::errc::no_such_file_or_directory && status.type() != std::filesystem::file_type::not_found) {
            if (ec || !std::filesystem::is_regular_file(status)) throw std::invalid_argument("not a readable regular file");
            const auto text = read_file(file);
            const auto value = parse(text);
            object_size(value.get(), 2);
            integer(field(value.get(), "schema"), 1, 1, "schema");
            auto* list = field(value.get(), "catalogs");
            const auto n = array_size(list, 0, max_catalogs, "catalogs");
            for (std::size_t i = 0; i < n; ++i) {
                catalog_number = i + 1;
                row_number = 0;
                auto* catalog = json_object_array_get_idx(list, i);
                object_size(catalog, 4);
                const auto name = text_field(catalog, "source", 255);
                const auto version = text_field(catalog, "version", 64);
                const int64_t updated = date(catalog, "updated") * seconds_per_day;
                auto* entries = field(catalog, "rows");
                const auto count = array_size(entries, 1, max_rows - (rows.size() - built_in_rows), "rows");
                for (std::size_t j = 0; j < count; ++j) {
                    row_number = j + 1;
                    auto* row = json_object_array_get_idx(entries, j);
                    object_size(row, 8);
                    const int hz = integer(field(row, "hz"), 1, std::numeric_limits<int>::max(), "hz");
                    const int64_t first = date(row, "from");
                    const int64_t last = date(row, "until");
                    const int begin = minute(row, "start", false);
                    const int end = minute(row, "end", true);
                    if (first >= last) throw std::invalid_argument("until must be after from");
                    if (begin == end) throw std::invalid_argument("start and end must differ");
                    rows.push_back({hz, weekdays(row), begin, end, first, last,
                                    std::string(text_field(row, "service", 64)), std::string(text_field(row, "station", 128))});
                }
                catalogs.push_back({std::string(name), std::string(version), updated, static_cast<int>(count)});
            }
            catalog_number = row_number = 0;
            check_keys(text, 2 + 4 * n + 8 * (rows.size() - built_in_rows));
        }
    } catch (const std::invalid_argument& error) {
        rows.resize(built_in_rows);
        catalogs.resize(built_in_catalogs);
        if (!warning.empty()) warning += "; ";
        warning += "Ignoring schedules.json";
        if (catalog_number) warning += " catalog " + std::to_string(catalog_number);
        if (row_number) warning += " row " + std::to_string(row_number);
        warning += ": ";
        warning += error.what();
    }
    std::ranges::sort(rows, [](const Row& a, const Row& b) {
        return std::tie(a.hz, a.service, a.station) < std::tie(b.hz, b.service, b.station);
    });
}

std::vector<ScheduleMatch> Schedule::likely(int hz, int64_t utc) const {
    std::vector<ScheduleMatch> matches;
    const int seconds = positive_mod(utc, seconds_per_day);
    const int minute = seconds / 60;
    const int64_t day = utc / seconds_per_day - (utc < 0 && seconds != 0);
    for (auto row = std::ranges::lower_bound(rows, hz, {}, &Row::hz); row != rows.end() && row->hz == hz; ++row) {
        if (!matches.empty() && matches.back().service == row->service && matches.back().station == row->station) continue;
        // An overnight occurrence belongs to the weekday and effective date when it started.
        const bool overnight = row->end < row->begin;
        const bool after_midnight = overnight && minute < row->end;
        if (!after_midnight && (minute < row->begin || (!overnight && minute >= row->end))) continue;
        const int64_t start_day = day - after_midnight;
        if (start_day < row->first || start_day >= row->last) continue;
        if (row->days != all_weekdays && !(row->days & (1 << positive_mod(start_day + 3, 7)))) continue;
        matches.push_back({row->service, row->station, hz});
    }
    if (hz==490000 || hz==518000 || hz==4209500) {
        // IMO NAVTEX Manual §5.2.5 Table 2: a nominal transmission window.
        // The header, not this slot, identifies the actual received bulletin.
        const char b1=char('A'+(minute/10)%24);
        matches.push_back({"NAVTEX",std::string("Nominal B1 slot ")+b1,hz});
    }
    if (const auto band = std::ranges::find(beacon_hz, hz); band != beacon_hz.end()) {
        // 4U1UN begins on 14.100 MHz at UTC midnight; each higher band lags one slot.
        const int slots = static_cast<int>(beacon_calls.size());
        const int slot = positive_mod(seconds / 10 - (band - beacon_hz.begin()), slots);
        const auto* call = beacon_calls[slot];
        if (std::ranges::none_of(matches, [call](const ScheduleMatch& match) {
            return match.service == beacon_service && match.station == call;
        })) matches.push_back({std::string(beacon_service), call, hz});
    }
    return matches;
}
} // namespace zdx
