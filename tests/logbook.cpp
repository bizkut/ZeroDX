#include "src/model/logbook.hpp"
#include "src/model/store.hpp"

#include <sqlite3.h>
#include <algorithm>
#include <memory>
#include <random>
#include <stdexcept>

namespace {
using namespace zdx;

void require(bool ok, const char* failure) {
    if (!ok) throw std::runtime_error(failure);
}

class TempDir {
public:
    TempDir() {
        const auto base = std::filesystem::temp_directory_path();
        std::random_device random;
        for (int attempt = 0; attempt < 8; ++attempt) {
            path = base / ("zerodx-logbook." + std::to_string(random()));
            if (std::filesystem::create_directory(path)) return;
        }
        throw std::runtime_error("create temporary logbook directory: name collisions");
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    std::filesystem::path path;
};

using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
Database open_sqlite(const std::filesystem::path& path, int flags) {
    sqlite3* raw = nullptr;
    const int rc = sqlite3_open_v2(path.c_str(), &raw, flags, nullptr);
    Database db(raw, sqlite3_close);
    require(rc == SQLITE_OK, "open fixture database");
    return db;
}

constexpr int64_t tick = 1'777'000'123LL * sample_rate;
constexpr int dial = 14'074'000;

Candidate listening_post() {
    return {{.id = "alpha'1", .name = "Harbor RX", .lat = 0.5, .lon = -1.0}, dial, {}};
}

void populate(Store& store) {
    const auto alpha = listening_post();
    store.log(alpha, Mode::FT8, tick + 2,
              {{"CQ K1ABC JJ00", 1250.f, 0.f}, {"CQ G4ABC JJ50", 900.f, 0.f}, {"PING %_", 1100.f, 0.f}});
    auto moved = alpha;
    moved.receiver.name = "New Harbor RX";
    moved.receiver.lon = 1;
    store.log(moved, Mode::FT8, tick + 4, {{"CQ K1ABC JJ00", 1250.f, 0.f}});
    moved.receiver.name = "Unlocated Harbor RX";
    moved.receiver.lon.reset();
    store.log(moved, Mode::FT8, tick + 3, {{"CQ G4ABC JJ50", 900.f, 0.f}});
    auto bravo = alpha;
    bravo.receiver.id = "bravo"; // same name and antenna, but an independent site
    store.log(bravo, Mode::FT8, tick + 5, {{"CQ K1ABC", 1250.f, 0.f}});
    store.log(alpha, Mode::FT4, tick + 6, {{"CQ K1ABC JJ00", 1250.f, 0.f}});
    auto low = alpha;
    low.dial = 7'074'000;
    store.log(low, Mode::FT8, tick + 7, {{"CQ K1ABC JJ00", 1250.f, 0.f}});
    auto renamed = alpha;
    renamed.receiver.name = "Renamed Harbor RX";
    store.log(renamed, Mode::FT8, tick + 8, Messages(34, {"CQ K1ABC JJ00", 1250.f, 0.f}));
    auto replay = alpha;
    replay.receiver.source = Source::Replay;
    store.log(replay, Mode::FT8, tick + 100, {{"CQ JA1ABC PM95", 1250.f, 0.f}});
}

const Site& site_with(const LogPage& page, std::string_view receiver, int reports) {
    const auto found = std::find_if(page.sites.begin(), page.sites.end(), [&](const Site& site) {
        return site.receiver == receiver && site.reports == reports;
    });
    require(found != page.sites.end(), "missing receiver/antenna summary");
    return *found;
}

void check_pages(const std::filesystem::path& path) {
    const auto page = read_log(path, {});
    require(page.total == 42 && page.stations == 2 && page.sites.size() == 4, "live report totals and site keys");
    require(page.rows.size() == 32 && page.rows.front().seq == 42 && page.rows.back().seq == 11,
            "page limit and descending tick/sequence");
    const auto& first = page.rows.front();
    require(first.tick == tick + 8 && first.id == "alpha'1" && first.receiver == "Renamed Harbor RX" &&
                first.mode == Mode::FT8 && first.dial == dial && first.hz == 1250.f &&
                first.tx.call == "K1ABC" && first.tx.grid == "JJ00" && first.antenna && first.km &&
                *first.km > 222 && *first.km < 223,
            "reported path or stored decode fields lost");
    const auto& original = site_with(page, "Renamed Harbor RX", 39);
    require(original.stations == 2 && original.longest && *original.longest > 1333 &&
                *original.longest < 1336 && original.farthest == "G4ABC",
            "path summary must include earlier pages and deduplicate calls");
    const auto& moved = site_with(page, "New Harbor RX", 1);
    require(moved.antenna && moved.antenna->lon == 1 && moved.longest && *moved.longest == 0 &&
                moved.farthest == "K1ABC", "a zero-length path is known and separate from the old antenna");
    const auto& no_grid = site_with(page, "Harbor RX", 1);
    require(no_grid.antenna && !no_grid.longest && no_grid.farthest.empty(), "no grid is not a zero-length path");
    const auto& unknown = site_with(page, "Unlocated Harbor RX", 1);
    require(!unknown.antenna && unknown.stations == 1 && !unknown.longest && unknown.farthest.empty(),
            "partial coordinates cannot place a receiver");

    const auto older = read_log(path, {.offset = 32});
    require(older.total == 42 && older.stations == 2 && older.sites.size() == 4 && older.rows.size() == 10 &&
                older.rows.front().seq == 10 && older.rows.back().seq == 1,
            "pagination must not change full-history summaries or repeat/skip final rows");
    require(older.rows[5].seq == 4 && older.rows[6].seq == 5 && !older.rows[6].antenna && !older.rows[6].km,
            "out-of-order inserts must follow UTC and preserve unknown path");
    const auto past_end = read_log(path, {.offset = 1000});
    require(past_end.rows.empty() && past_end.total == 42 && past_end.stations == 2,
            "out-of-range pagination preserves aggregate counts");
}

void check_filters(const std::filesystem::path& path) {
    const auto country = country_of("G4ABC");
    const auto us = country_of("K1ABC");
    require(!country.empty() && !us.empty() && country != us, "known fixture countries");
    require(known_countries(path) == std::set<std::string>{us, country}, "Hunter countries must come from live reports");
    require(read_log(path, {.query = country}).total == 2 && read_log(path, {.query = "g4AbC"}).total == 2 &&
                read_log(path, {.query = "jJ50"}).total == 2 && read_log(path, {.query = "pInG %_"}).total == 1 &&
                read_log(path, {.query = "%"}).total == 1 && read_log(path, {.query = "_"}).total == 1 &&
                read_log(path, {.query = "RENAMED harbor rx"}).total == 34 &&
                read_log(path, {.query = "ALPHA'1"}).total == 41,
            "case-insensitive literal search across station, grid, country, payload and receiver");
    const auto filtered = read_log(path, {.query = "k1abc", .receiver_id = "alpha'1", .band = 20, .mode = Mode::FT8});
    require(filtered.total == 36 && filtered.stations == 1 && filtered.sites.size() == 2 &&
                filtered.rows.size() == 32 && site_with(filtered, "Renamed Harbor RX", 35).farthest == "K1ABC",
            "filters compose before pagination and path summaries");
    const auto ft4 = read_log(path, {.receiver_id = "alpha'1", .band = 20, .mode = Mode::FT4});
    const auto forty = read_log(path, {.band = 40});
    require(ft4.total == 1 && ft4.rows.front().mode == Mode::FT4 && forty.total == 1 &&
                forty.rows.front().dial == 7'074'000 && read_log(path, {.receiver_id = "ALPHA'1"}).total == 0,
            "mode, band and receiver ID filters do not leak nonmatching reports");
    std::stop_source cancel;
    cancel.request_stop();
    const auto canceled = read_log(path, {}, cancel.get_token());
    require(canceled.rows.empty() && canceled.sites.empty() && canceled.total == 0 && canceled.stations == 0,
            "canceled reads cannot publish results");
}

void check_legacy(const std::filesystem::path& path) {
    // v0.4 used the same report layout in rollback-journal mode. Open it without a Store migration.
    {
        const auto db = open_sqlite(path, SQLITE_OPEN_READWRITE);
        const auto add_replay = std::string(R"sql(
            PRAGMA journal_mode = DELETE;
            INSERT INTO reports(receiver_id, receiver_name, source, latitude, longitude, mode, utc_tick,
                                dial_hz, audio_hz, rf_hz, dt_seconds, text)
            SELECT receiver_id, receiver_name, )sql") + std::to_string(int(Source::Replay)) + R"sql(,
                   latitude, longitude, mode, utc_tick + 100, dial_hz, audio_hz, rf_hz, dt_seconds, 'CQ JA1ABC PM95'
            FROM reports ORDER BY seq DESC LIMIT 1
        )sql";
        require(sqlite3_exec(db.get(), add_replay.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK,
                "prepare rollback-journal fixture");
    }
    check_pages(path);
    check_filters(path);
}

void check_concurrent_write(const std::filesystem::path& path) {
    Store store(path);
    auto pair = listening_post();
    pair.receiver.lat = 0;
    pair.receiver.lon = 0;
    store.log(pair, Mode::FT8, tick, {{"CQ K1ABC JJ00", 1250.f, 0.f}, {"CQ G4ABC JJ50", 900.f, 0.f}});
    const auto db = open_sqlite(path, SQLITE_OPEN_READONLY);
    sqlite3_stmt* raw = nullptr;
    const int rc = sqlite3_prepare_v2(db.get(), "SELECT seq FROM reports ORDER BY seq", -1, &raw, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> reader(raw, sqlite3_finalize);
    require(rc == SQLITE_OK && sqlite3_step(raw) == SQLITE_ROW, "pin station history reader snapshot");
    store.log(pair, Mode::FT8, tick + 1, {{"CQ K1ABC JJ00", 1250.f, 0.f}});
    const auto page = read_log(path, {});
    require(page.total == 3 && page.rows.front().antenna && page.rows.front().km &&
                *page.rows.front().km > 124 && *page.rows.front().km < 125,
            "a pinned reader cannot block Store writes; (0,0) is a valid antenna");
    require(sqlite3_step(raw) == SQLITE_ROW && sqlite3_column_int(raw, 0) == 2 && sqlite3_step(raw) == SQLITE_DONE,
            "reader snapshot changed under a live write");
}
} // namespace

int main() {
    const TempDir tmp;
    const auto path = tmp.path / "store.sqlite";
    require(read_log(path, {}).total == 0 && known_countries(path).empty() && !std::filesystem::exists(path),
            "a read must not create a missing database");
    {
        const auto db = open_sqlite(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        require(read_log(path, {}).rows.empty() && known_countries(path).empty(), "empty database without schema");
    }
    {
        Store store(path);
        require(read_log(path, {}).total == 0 && known_countries(path).empty(), "empty report log");
        populate(store);
        check_pages(path);
        check_filters(path);
    }
    check_legacy(path);
    check_concurrent_write(tmp.path / "concurrent.sqlite");
}
