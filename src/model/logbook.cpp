#include "logbook.hpp"

#include <sqlite3.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <stdexcept>
#include <utility>

namespace zdx {
namespace {
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
struct Interrupted {};

void check(sqlite3* db, int rc, const char* operation, int expected = SQLITE_OK) {
    if (rc == SQLITE_INTERRUPT) throw Interrupted{};
    if (rc != expected)
        throw std::runtime_error(std::string(operation) + ": " + (db ? sqlite3_errmsg(db) : sqlite3_errstr(rc)));
}

Statement prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* raw = nullptr;
    const int rc = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    Statement stmt(raw, sqlite3_finalize);
    check(db, rc, "prepare station history");
    return stmt;
}

bool next(sqlite3_stmt* stmt) {
    const int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) return true;
    check(sqlite3_db_handle(stmt), rc, "read station history", SQLITE_DONE);
    return false;
}

Database open_reports(const std::filesystem::path& path, std::stop_token* stop = nullptr) {
    sqlite3* raw = nullptr;
    const int rc = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    Database db(raw, sqlite3_close);
    if (rc == SQLITE_CANTOPEN) {
        std::error_code error;
        if (!std::filesystem::exists(path, error) && !error) return Database(nullptr, sqlite3_close);
    }
    check(raw, rc, "open station history");
    if (stop && stop->stop_possible()) {
        sqlite3_progress_handler(raw, 1000, [](void* context) -> int {
            return static_cast<std::stop_token*>(context)->stop_requested();
        }, stop);
    }
    auto schema = prepare(raw, "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'reports'");
    if (!next(schema.get())) return Database(nullptr, sqlite3_close);
    return db;
}

std::string_view text(sqlite3_stmt* stmt, int column) {
    const auto* data = sqlite3_column_text(stmt, column);
    if (!data)
        throw std::runtime_error(std::string("read report text: ") + sqlite3_errmsg(sqlite3_db_handle(stmt)));
    return {reinterpret_cast<const char*>(data), size_t(sqlite3_column_bytes(stmt, column))};
}

std::optional<Point> antenna_at(sqlite3_stmt* stmt, int lat_col, int lon_col) {
    if (sqlite3_column_type(stmt, lat_col) == SQLITE_NULL || sqlite3_column_type(stmt, lon_col) == SQLITE_NULL)
        return {};
    const double lat = sqlite3_column_double(stmt, lat_col);
    const double lon = sqlite3_column_double(stmt, lon_col);
    if (!(std::abs(lat) <= 90 && std::abs(lon) <= 180)) return {};
    return Point{lat, lon};
}

constexpr char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; }

bool contains(std::string_view text, std::string_view lower_query) {
    // The query is nonempty here; search bytes literally (including %, _ and NUL).
    return std::search(text.begin(), text.end(), lower_query.begin(), lower_query.end(),
                       [](char c, char q) { return lower_ascii(c) == q; }) != text.end();
}
} // namespace

LogPage read_log(const std::filesystem::path& path, const LogFilter& filter, std::stop_token stop) try {
    if (stop.stop_requested()) return {};
    const auto db = open_reports(path, &stop);
    if (!db) return {};
    const auto stmt = prepare(db.get(), R"sql(
        SELECT seq, utc_tick, receiver_id, receiver_name, latitude, longitude, dial_hz, mode, audio_hz, text
        FROM reports
        WHERE source <> ?1 AND (?2 IS NULL OR receiver_id = ?2) AND (?3 IS NULL OR mode = ?3)
        ORDER BY utc_tick DESC, seq DESC
    )sql");
    auto* s = stmt.get();
    check(db.get(), sqlite3_bind_int(s, 1, int(Source::Replay)), "exclude replay reports");
    if (!filter.receiver_id.empty())
        check(db.get(), sqlite3_bind_text64(s, 2, filter.receiver_id.data(), filter.receiver_id.size(),
                                           SQLITE_STATIC, SQLITE_UTF8), "filter report receiver");
    if (filter.mode) check(db.get(), sqlite3_bind_int(s, 3, int(*filter.mode)), "filter report mode");

    LogPage page;
    const int offset = std::max(0, filter.offset);
    std::string query = filter.query;
    std::transform(query.begin(), query.end(), query.begin(), lower_ascii);
    using Position = std::optional<std::pair<double, double>>;
    using SiteIndex = std::map<Position, size_t>;
    std::map<std::string, SiteIndex, std::less<>> receiver_sites;
    std::set<std::string> calls;
    std::set<std::pair<size_t, std::string_view>> calls_by_site;
    while (next(s)) {
        if (stop.stop_requested()) return {};
        const int dial = sqlite3_column_int(s, 6);
        if (filter.band && band_meters(dial) != filter.band) continue;
        const auto id = text(s, 2);
        auto receiver = text(s, 3);
        if (receiver.empty()) receiver = id;
        const auto mode = Mode(sqlite3_column_int(s, 7));
        const auto payload = text(s, 9);
        auto tx = station(mode, payload);
        if (!query.empty() && !contains(payload, query) && !contains(id, query) && !contains(receiver, query) &&
            !contains(tx.call, query) && !contains(tx.grid, query) && !contains(tx.country, query)) continue;

        const auto antenna = antenna_at(s, 4, 5);
        Position position;
        if (antenna) position.emplace(antenna->lat, antenna->lon);
        auto group = receiver_sites.lower_bound(id);
        if (group == receiver_sites.end() || group->first != id)
            group = receiver_sites.emplace_hint(group, id, SiteIndex{});
        const auto [location, added] = group->second.try_emplace(position, page.sites.size());
        const auto index = location->second;
        if (added) page.sites.push_back({std::string(receiver), antenna, 0, 0, {}, {}});
        auto& site = page.sites[index];
        ++site.reports;
        if (!tx.call.empty() && calls_by_site.insert({index, *calls.insert(tx.call).first}).second) ++site.stations;

        std::optional<double> km;
        if (antenna) {
            if (const auto target = maidenhead(tx.grid)) {
                km = distance_km(*antenna, *target);
                if (!site.longest || *km > *site.longest) {
                    site.longest = km;
                    site.farthest = tx.call;
                }
            }
        }
        if (page.total >= offset && page.rows.size() < log_page_size) {
            if (page.rows.empty()) page.rows.reserve(log_page_size);
            page.rows.push_back({sqlite3_column_int64(s, 0), sqlite3_column_int64(s, 1), std::string(id),
                                 std::string(receiver), std::string(payload), antenna, dial, mode,
                                 float(sqlite3_column_double(s, 8)), std::move(tx), km});
        }
        ++page.total;
    }
    page.stations = int(calls.size());
    if (stop.stop_requested()) return {};
    return page;
} catch (const Interrupted&) {
    return {};
}

std::set<std::string> known_countries(const std::filesystem::path& path) {
    std::set<std::string> countries;
    const auto db = open_reports(path);
    if (!db) return countries;
    const auto stmt = prepare(db.get(), "SELECT mode, text FROM reports WHERE source <> ?1");
    auto* s = stmt.get();
    check(db.get(), sqlite3_bind_int(s, 1, int(Source::Replay)), "exclude replay reports");
    while (next(s)) {
        auto tx = station(Mode(sqlite3_column_int(s, 0)), text(s, 1));
        if (!tx.country.empty()) countries.insert(std::move(tx.country));
    }
    return countries;
}
} // namespace zdx
