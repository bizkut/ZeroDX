#include "src/model/store.hpp"

#include <sqlite3.h>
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
            path = base / ("zerodx-store." + std::to_string(random()));
            if (std::filesystem::create_directory(path)) return;
        }
        throw std::runtime_error("create temporary store directory: name collisions");
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    std::filesystem::path path;
};

using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Query = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Database inspect(const std::filesystem::path& path) {
    sqlite3* raw = nullptr;
    const auto rc = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    Database db(raw, sqlite3_close);
    require(rc == SQLITE_OK, "open persisted store for inspection");
    return db;
}

Query query(sqlite3* db, const char* sql) {
    sqlite3_stmt* raw = nullptr;
    const auto rc = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    Query result(raw, sqlite3_finalize);
    require(rc == SQLITE_OK, "prepare store inspection query");
    return result;
}

std::string text(sqlite3_stmt* query, int column) {
    const auto* value = sqlite3_column_text(query, column);
    require(value != nullptr, "read persisted report text");
    return {reinterpret_cast<const char*>(value), size_t(sqlite3_column_bytes(query, column))};
}

template<class F>
void require_failure(F operation, const char* failure) {
    try {
        operation();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error(failure);
}

constexpr int64_t now = 1'777'000'123;
constexpr int64_t tick = now * sample_rate + sample_rate / 2;
constexpr int dial = 14'074'000;
constexpr int64_t limit = 2 * 24 * 60 * 60;
const std::string favorite_key = "favorite:rx'1";
const std::string binary_value("name\0suffix", 11);

void populate(const std::filesystem::path& path, Candidate pair) {
    Store store(path);
    require(store.get("missing", "default") == "default" && store.get("missing").empty(), "missing settings");
    store.set("mode", "FT8");
    store.set("mode", "FT4");
    store.set("label", binary_value);
    store.set("empty", "");
    store.set(favorite_key, "1");

    store.observe({"future", Mode::FT8, dial, now + 1, 15, 1, 1, false});
    store.observe({"stale", Mode::FT8, dial, now - limit, 15, 1, 1, false});
    store.observe({"recent", Mode::FT4, 7'047'500, now - limit + 1, 30, 8, 3, false});
    store.observe({pair.receiver.id, Mode::FT8, dial, now, 15, 0, 0, false});
    store.observe({"failed", Mode::FT8, dial, now, 0, 0, 0, true});

    store.log(pair, Mode::FT8, tick, {{"CQ N0CALL FN42", 1234.5f, -0.25f}, {"73", 2280.f, 0.5f}});
    store.log(pair, Mode::FT8, tick + 1, {});
    pair.receiver.id = "unknown";
    pair.receiver.lat.reset();
    pair.receiver.lon.reset();
    store.log(pair, Mode::FT4, tick + 2, {{"CQ K1ABC", 800.f, 0.f}});
    pair.receiver.source = Source::Replay;
    store.log(pair, Mode::FT8, tick + 3, {{"REPLAY", 1000.f, 0.f}});
}

void reopen(const std::filesystem::path& path) {
    Store store(path);
    require(store.get("mode") == "FT4" && store.get("label") == binary_value &&
            store.get("empty", "default").empty() && store.get(favorite_key, "0") == "1", "settings after reopen");
    const auto rows = store.history(now);
    require(rows.size() == 3, "history included expired or future observations");
    require(rows[0].id == "failed" && rows[0].failed && rows[0].seconds == 0 &&
            rows[1].id == "rx'1" && !rows[1].failed && rows[1].seconds == 15 && rows[1].messages == 0,
            "history lost failure or quiet-window evidence");
    const auto& row = rows.back();
    require(row.id == "recent" && row.mode == Mode::FT4 && row.dial == 7'047'500 &&
            row.utc == now - limit + 1 && row.seconds == 30 && row.messages == 8 && row.stations == 3,
            "history lost band/mode/time or observation counts");
    require(store.history(now + limit + 1).empty(), "history aged from insertion instead of query time");
}

void reports(const std::filesystem::path& path) {
    const auto db = inspect(path);
    const auto report = query(db.get(), R"sql(
        SELECT receiver_id, receiver_name, source, latitude, longitude,
               mode, utc_tick, dial_hz, audio_hz, rf_hz, dt_seconds, text
        FROM reports ORDER BY seq
    )sql");
    auto* s = report.get();
    require(sqlite3_step(s) == SQLITE_ROW && text(s, 0) == "rx'1" && text(s, 1) == "Listening post" &&
            sqlite3_column_int(s, 2) == int(Source::KiwiIQ) && sqlite3_column_double(s, 3) == 0.0 &&
            sqlite3_column_type(s, 3) == SQLITE_FLOAT && sqlite3_column_double(s, 4) == -123.25,
            "decode receiver identity or location lost");
    require(sqlite3_column_int(s, 5) == int(Mode::FT8) && sqlite3_column_int64(s, 6) == tick &&
            sqlite3_column_int(s, 7) == dial && sqlite3_column_double(s, 8) == 1234.5 &&
            sqlite3_column_double(s, 9) == dial + 1234.5 && sqlite3_column_double(s, 10) == -0.25 &&
            text(s, 11) == "CQ N0CALL FN42", "decode timestamp, RF, offsets or payload lost");
    require(sqlite3_step(s) == SQLITE_ROW && sqlite3_column_int64(s, 6) == tick &&
            sqlite3_column_double(s, 8) == 2280.0 && text(s, 11) == "73", "second slot message lost");
    require(sqlite3_step(s) == SQLITE_ROW && text(s, 0) == "unknown" &&
            sqlite3_column_type(s, 3) == SQLITE_NULL && sqlite3_column_type(s, 4) == SQLITE_NULL &&
            sqlite3_column_int(s, 5) == int(Mode::FT4) && sqlite3_column_int64(s, 6) == tick + 2,
            "invented unknown coordinates or lost FT4 slot time");
    require(sqlite3_step(s) == SQLITE_DONE, "stored replay or empty slot as a live report");
}

void rollback(const std::filesystem::path& path, const Candidate& pair) {
    const auto db = inspect(path);
    require(sqlite3_exec(db.get(), R"sql(
        CREATE TRIGGER reject_report BEFORE INSERT ON reports WHEN NEW.text = 'reject'
        BEGIN SELECT RAISE(ABORT, 'cannot insert report'); END
    )sql", nullptr, nullptr, nullptr) == SQLITE_OK, "install report failure trigger");
    Store store(path);
    require_failure([&] {
        store.log(pair, Mode::FT8, tick + 4, {{"partial", 1000.f, 0.f}, {"reject", 1000.f, 0.f}});
    }, "database write error was hidden");
    store.log(pair, Mode::FT8, tick + 5, {{"later", 1000.f, 0.f}});
    const auto stamped = query(db.get(), "SELECT text FROM reports WHERE text IN ('partial', 'later')");
    require(sqlite3_step(stamped.get()) == SQLITE_ROW && text(stamped.get(), 0) == "later" &&
            sqlite3_step(stamped.get()) == SQLITE_DONE, "partial batch or unusable store after rollback");
}
} // namespace

int main() {
    const TempDir tmp;
    const auto path = tmp.path / "store.sqlite";
    zdx::Candidate pair;
    pair.receiver.id = "rx'1";
    pair.receiver.name = "Listening post";
    pair.receiver.source = zdx::Source::KiwiIQ;
    pair.receiver.lat = 0;
    pair.receiver.lon = -123.25;
    pair.dial = dial;
    populate(path, pair);
    reopen(path);
    reports(path);
    rollback(path, pair);
    require_failure([&] { zdx::Store invalid(path / "child.sqlite"); }, "database open error was hidden");
}
