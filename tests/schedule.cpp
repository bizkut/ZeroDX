#include "core/schedule.hpp"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace {
using zdx::Schedule;

void require(bool ok, const char* failure) {
    if (!ok) throw std::runtime_error(failure);
}

int64_t utc(int y, unsigned m, unsigned d, int hh = 0, int mm = 0, int ss = 0) {
    using namespace std::chrono;
    return (sys_days(year(y) / m / d) + hours(hh) + minutes(mm) + seconds(ss)).time_since_epoch().count();
}

bool has(const Schedule& schedule, int hz, int64_t time, std::string_view station) {
    return std::ranges::any_of(schedule.likely(hz, time), [=](const auto& match) {
        return match.station == station && match.hz == hz;
    });
}

struct TempDirectory {
    std::filesystem::path path;
    TempDirectory() {
        auto pattern = (std::filesystem::temp_directory_path() / "zdx-schedule-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "cannot create temporary schedule directory");
        path = pattern;
    }
    ~TempDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void write(const std::filesystem::path& root, std::string_view text) {
    std::ofstream out(root / "schedules.json", std::ios::binary);
    out << text;
    out.close();
    require(static_cast<bool>(out), "cannot write fixture schedule");
}

constexpr std::string_view overnight = R"({
    "hz":6070000,"service":"Broadcast","station":"Night Radio",
    "from":"2024-03-01","until":"2024-03-02","weekdays":[4,5,6],"start":"23:50","end":"00:10"
})";
constexpr std::string_view leap_day = R"({
    "hz":518000,"service":"NAVTEX","station":"Leap station",
    "from":"2024-02-29","until":"2024-03-02","weekdays":[4],"start":"00:00","end":"24:00"
})";
constexpr std::string_view old_sunday = R"({
    "hz":9101000,"service":"WeatherFax","station":"Old Sunday",
    "from":"1969-12-28","until":"1969-12-29","weekdays":[7],"start":"23:59","end":"00:01"
})";

std::string catalog(std::string_view source, std::string_view rows) {
    return std::string(R"({"source":")") + std::string(source) + R"(","version":"r2","updated":"2024-02-29","rows":[)" +
           std::string(rows) + "]}";
}

std::string file(std::string_view catalogs) {
    return std::string(R"({"schema":1,"catalogs":[)") + std::string(catalogs) + "]}\n";
}

void builtins(const std::filesystem::path& root) {
    const Schedule schedule(root);
    require(schedule.warning.empty(), "missing optional schedule is not an error");
    const auto midnight = utc(2026, 12, 18);
    require(has(schedule, 5000000, midnight, "WWV") && has(schedule, 5000000, midnight, "WWVH"),
            "shared time-standard channel should report both NIST stations");
    require(has(schedule, 25000000, midnight, "WWV") && !has(schedule, 25000000, midnight, "WWVH"),
            "25 MHz belongs to WWV, not WWVH");
    require(has(schedule, 2500000, midnight, "BPM") && !has(schedule, 2500000, midnight + 3600, "BPM") &&
            has(schedule, 2500000, midnight + 7 * 3600 + 30 * 60, "BPM"), "BPM UTC window");
    require(has(schedule, 7850000, utc(2026, 6, 21, 23, 59, 59), "CHU") &&
            schedule.likely(7850000, utc(2026, 6, 22)).empty(), "retired station matched as active");

    require(has(schedule, 14100000, midnight - 1, "YV5B") &&
            has(schedule, 14100000, midnight + 9, "4U1UN") &&
            has(schedule, 14100000, midnight + 10, "VE8AT") &&
            has(schedule, 14100000, midnight + 180, "4U1UN"), "beacon slot or cycle boundary");
    require(has(schedule, 18110000, midnight, "YV5B") &&
            has(schedule, 18110000, midnight + 10, "4U1UN") &&
            has(schedule, 28200000, midnight + 40, "4U1UN"), "beacon band phase");
    require(schedule.likely(14100001, midnight).empty(), "nearby frequency is not the scheduled carrier");
    require(has(schedule,518000,midnight+599,"Nominal B1 slot A") &&
            has(schedule,490000,midnight+600,"Nominal B1 slot B") &&
            has(schedule,4209500,midnight+14399,"Nominal B1 slot X") &&
            has(schedule,518000,midnight+14400,"Nominal B1 slot A"),"NAVTEX slot boundary or band");
    require(has(schedule,5505000,midnight,"Shannon") && has(schedule,7646000,midnight,"DDH7"),
            "aviation and marine broadcast frequency");
}

void imports(const std::filesystem::path& root) {
    write(root, file(catalog("Experimental feeds", std::string(overnight) + "," + std::string(leap_day) + "," +
                             std::string(old_sunday)) + "," + catalog("Second: feed", overnight)));
    const Schedule schedule(root);
    require(schedule.warning.empty(), "valid import rejected");
    const auto source = std::ranges::find(schedule.catalogs, "Experimental feeds", &zdx::CatalogInfo::name);
    require(source != schedule.catalogs.end() && source->version == "r2" && source->updated == utc(2024, 2, 29) &&
            source->entries == 3, "import lost catalog provenance");
    require(!has(schedule, 6070000, utc(2024, 3, 1, 0, 5), "Night Radio"),
            "overnight broadcast cannot start before effective interval");
    require(!has(schedule, 6070000, utc(2024, 3, 1, 23, 49, 59), "Night Radio"), "broadcast matched before start");
    const auto at_start = schedule.likely(6070000, utc(2024, 3, 1, 23, 50));
    require(at_start.size() == 1 && at_start.front().station == "Night Radio" && at_start.front().service == "Broadcast",
            "start inclusive; duplicate source must not duplicate station");
    require(has(schedule, 6070000, utc(2024, 3, 2), "Night Radio") &&
            has(schedule, 6070000, utc(2024, 3, 2, 0, 9, 59), "Night Radio"), "overnight uses start weekday and date");
    require(!has(schedule, 6070000, utc(2024, 3, 2, 0, 10), "Night Radio") &&
            !has(schedule, 6070000, utc(2024, 3, 2, 23, 50), "Night Radio") &&
            !has(schedule, 6070000, utc(2024, 3, 7, 23, 55), "Night Radio"), "end-exclusive or expired row matched");
    require(has(schedule, 518000, utc(2024, 2, 29), "Leap station") &&
            has(schedule, 518000, utc(2024, 2, 29, 23, 59, 59), "Leap station") &&
            !has(schedule, 518000, utc(2024, 3, 1), "Leap station"), "weekday filtering or 24:00 boundary");
    require(has(schedule, 9101000, utc(1969, 12, 29), "Old Sunday") &&
            !has(schedule, 9101000, utc(1969, 12, 29, 0, 1), "Old Sunday"), "pre-epoch UTC weekday wrap");
}

void invalid(const std::filesystem::path& root) {
    const auto valid = file(catalog("Test catalog", overnight));
    const auto expect_rejected = [&](std::string_view text) {
        write(root, text);
        const Schedule loaded(root);
        require(!loaded.warning.empty(), "invalid schedule not reported");
        require(std::ranges::find(loaded.catalogs, "Test catalog", &zdx::CatalogInfo::name) == loaded.catalogs.end() &&
                loaded.likely(6070000, utc(2024, 3, 1, 23, 55)).empty(), "invalid import was not atomic");
        require(has(loaded, 20000000, utc(2024, 3, 1), "WWV"), "invalid import removed built-ins");
    };
    const auto reject_change = [&](std::string_view before, std::string_view after) {
        std::string broken = valid;
        const auto pos = broken.find(before);
        require(pos != std::string::npos, "missing fixture replacement");
        broken.replace(pos, before.size(), after);
        expect_rejected(broken);
    };
    expect_rejected("");
    expect_rejected(valid + "{}");
    expect_rejected(file(catalog("Test catalog", overnight) + "," + catalog("Bad catalog", "{}")));
    reject_change(R"("schema":1)", R"("schema":2)");
    reject_change(R"("hz":6070000)", R"("hz":6070000.0)");
    reject_change(R"("hz":6070000)", R"("hz":0)");
    reject_change(R"("hz":6070000)", R"("hz":2147483648)");
    reject_change(R"("hz":6070000)", R"("hz":123,"hz":6070000)");
    reject_change(R"("hz":6070000)", R"("hz\u0000extra":6070000)");
    reject_change(R"("hz":6070000)", R"("unknown":6070000)");
    reject_change("2024-02-29", "2023-02-29");
    reject_change("2024-03-02", "2024-03-01");
    reject_change("23:50", "24:00");
    reject_change("00:10", "23:50");
    reject_change("00:10", "00:60");
    reject_change("[4,5,6]", "[4,4]");
    reject_change("[4,5,6]", "[0]");
    reject_change("[4,5,6]", "[]");
    reject_change("Night Radio", " ");
    reject_change("Night Radio", R"(Night\nRadio)");
    expect_rejected(valid + std::string(2 * 1024 * 1024, ' '));
}
void write_eibi(const std::filesystem::path& file, std::string_view rows) {
    std::ofstream out(file, std::ios::binary);
    out << "# EiBi B26 2026-10-25 2027-03-29 2026-12-05 http://example/sked-b26.csv\n" << rows;
    out.close();
    require(static_cast<bool>(out), "cannot write fixture eibi.tsv");
}

void eibi(const std::filesystem::path& root) {
    std::filesystem::remove(root / "schedules.json");
    const auto local = root / "eibi.tsv", bundled = root / "bundled.tsv";
    write_eibi(bundled, "9595000\t127\t540\t600\t2026-10-25\t2027-03-29\tBundled Radio [TWN], Mandarin\n");
    write_eibi(local,
               // Monday to Friday 07:50-14:00.
               "3925000\t31\t470\t840\t2026-10-25\t2027-03-29\tWeekday Radio [J], Japanese\n"
               // Overnight 23:30-00:30, every day.
               "6000000\t127\t1410\t30\t2026-10-25\t2027-03-29\tNight Radio [CUB], Spanish\n"
               // 23 December only.
               "1386000\t127\t870\t900\t2026-12-23\t2026-12-24\tOne Day Radio [D], German\n");
    {
        const Schedule schedule(root, bundled);
        require(schedule.warning.empty(), "valid eibi.tsv reported a warning");
        const auto info = std::ranges::find(schedule.catalogs, std::string("EiBi"), &zdx::CatalogInfo::name);
        require(info != schedule.catalogs.end() && info->version == "B26" && info->entries == 3 &&
                info->updated == utc(2026, 12, 5), "EiBi catalog info");
        require(has(schedule, 3925000, utc(2026, 12, 21, 8), "Weekday Radio [J], Japanese"), "weekday row missed (Monday)");
        require(!has(schedule, 3925000, utc(2026, 12, 26, 8), "Weekday Radio [J], Japanese"), "weekday row matched a Saturday");
        require(!has(schedule, 3925000, utc(2027, 3, 29, 8), "Weekday Radio [J], Japanese"), "row matched after the season");
        require(!has(schedule, 3925000, utc(2026, 12, 21, 14), "Weekday Radio [J], Japanese"), "end minute is exclusive");
        require(has(schedule, 6000000, utc(2026, 12, 22, 0, 15), "Night Radio [CUB], Spanish"), "overnight row missed after midnight");
        require(has(schedule, 1386000, utc(2026, 12, 23, 14, 40), "One Day Radio [D], German") &&
                !has(schedule, 1386000, utc(2026, 12, 24, 14, 40), "One Day Radio [D], German"), "single-date row");
        require(!has(schedule, 9595000, utc(2026, 12, 21, 9, 30), "Bundled Radio [TWN], Mandarin"),
                "the bundled file was used although the configuration folder has one");
    }
    std::filesystem::remove(local);
    {
        const Schedule schedule(root, bundled);
        require(has(schedule, 9595000, utc(2026, 12, 21, 9, 30), "Bundled Radio [TWN], Mandarin"), "bundled eibi.tsv not used");
    }
    // A malformed override is dropped whole; the bundled file is used instead
    // and the built-ins stay.
    write_eibi(local, "3925000\t31\t470\t840\t2026-10-25\t2027-03-29\tGood [J], Japanese\n"
                      "3925000\t31\t470\t470\t2026-10-25\t2027-03-29\tBad [J], Japanese\n");
    {
        const Schedule schedule(root, bundled);
        require(schedule.warning == "Ignoring eibi.tsv line 3: bad row", "malformed eibi.tsv warning");
        require(!has(schedule, 3925000, utc(2026, 12, 21, 8), "Good [J], Japanese"), "partial EiBi catalog kept");
        require(has(schedule, 9595000, utc(2026, 12, 21, 9, 30), "Bundled Radio [TWN], Mandarin"),
                "malformed override did not fall back to the bundled file");
        require(has(schedule, 20000000, utc(2024, 3, 1), "WWV"), "malformed eibi.tsv removed built-ins");
    }
    std::filesystem::remove(local);
    std::filesystem::remove(bundled);
    // The packaged data.
    const Schedule shipped({}, ZDX_EIBI_DATA);
    const auto info = std::ranges::find(shipped.catalogs, std::string("EiBi"), &zdx::CatalogInfo::name);
    require(shipped.warning.empty() && info != shipped.catalogs.end() && info->entries > 5000, "bundled eibi.tsv");
    require(has(shipped, 3925000, utc(2026, 12, 21, 8), "Radio Nikkei 1 [J], Japanese"), "bundled data lacks Radio Nikkei");
    // Shortening never merges distinct services, and every hint fits the line.
    require(has(shipped, 5643000, utc(2026, 12, 21, 8), "San Francisco Radio CWP [USA]") &&
            has(shipped, 5643000, utc(2026, 12, 21, 8), "San Francisco Radio SP [USA]"), "distinct services merged");
    std::ifstream rows(ZDX_EIBI_DATA);
    for (std::string line; std::getline(rows, line);)
        if (!line.starts_with('#')) require(line.size() - line.rfind('\t') - 1 <= 34, "station text longer than 34");
}
} // namespace

int main() {
    const TempDirectory temp;
    builtins(temp.path);
    imports(temp.path);
    invalid(temp.path);
    eibi(temp.path);
}
