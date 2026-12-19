#include "store.hpp"

#include <sqlite3.h>
#include <limits>
#include <stdexcept>

namespace zdx {
namespace {
constexpr int history_age = 2 * 24 * 60 * 60; // The ranking window.
constexpr int history_limit = 32'768;
constexpr int report_limit = 50'000;

int64_t oldest_history(int64_t utc) {
    constexpr auto minimum = std::numeric_limits<int64_t>::min();
    return utc < minimum + history_age - 1 ? minimum : utc - (history_age - 1);
}

void check(sqlite3* db, int rc, const char* operation, int expected = SQLITE_OK) {
    if (rc != expected)
        throw std::runtime_error(std::string(operation) + ": " +
                                 (db ? sqlite3_errmsg(db) : sqlite3_errstr(rc)));
}

void execute(sqlite3* db, const char* sql, const char* operation) {
    check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr), operation);
}

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) { execute(db_, "BEGIN", "begin store transaction"); }
    ~Transaction() {
        if (db_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    void commit() {
        execute(db_, "COMMIT", "commit store transaction");
        db_ = nullptr;
    }
private:
    sqlite3* db_;
};

using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

Database open_database(const std::filesystem::path& path) {
    sqlite3* raw = nullptr;
    const auto rc = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    Database db(raw, sqlite3_close);
    check(raw, rc, "open store");
    check(raw, sqlite3_busy_timeout(raw, 1000), "configure store timeout");
    execute(raw, "PRAGMA journal_mode = WAL", "enable concurrent store reads");
    Transaction tx(raw);
    execute(raw, R"sql(
        CREATE TABLE IF NOT EXISTS observations (
            seq INTEGER PRIMARY KEY,
            receiver_id TEXT NOT NULL,
            mode INTEGER NOT NULL,
            dial_hz INTEGER NOT NULL,
            utc INTEGER NOT NULL,
            seconds INTEGER NOT NULL,
            messages INTEGER NOT NULL,
            stations INTEGER NOT NULL,
            failed INTEGER NOT NULL
        );
        CREATE INDEX IF NOT EXISTS observations_by_utc ON observations(utc);
        CREATE TABLE IF NOT EXISTS reports (
            seq INTEGER PRIMARY KEY,
            receiver_id TEXT NOT NULL,
            receiver_name TEXT NOT NULL,
            source INTEGER NOT NULL,
            latitude REAL,
            longitude REAL,
            mode INTEGER NOT NULL,
            utc_tick INTEGER NOT NULL,
            dial_hz INTEGER NOT NULL,
            audio_hz REAL NOT NULL,
            rf_hz REAL NOT NULL,
            dt_seconds REAL NOT NULL,
            text TEXT NOT NULL
        );
        CREATE TABLE IF NOT EXISTS settings (
            key TEXT PRIMARY KEY,
            value TEXT NOT NULL
        ) WITHOUT ROWID;
    )sql", "initialize store schema");
    tx.commit();
    return db;
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db_(db), stmt_(nullptr, sqlite3_finalize) {
        sqlite3_stmt* raw = nullptr;
        const auto rc = sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr);
        stmt_.reset(raw);
        check(db_, rc, "prepare store statement");
    }

    // Reset and release borrowed string bindings on every exit, including errors.
    class Use {
    public:
        explicit Use(Statement& statement) : db_(statement.db_), stmt_(statement.stmt_.get()) {}
        ~Use() {
            sqlite3_reset(stmt_);
            sqlite3_clear_bindings(stmt_);
        }
        void integer(int column, int64_t value) {
            check(db_, sqlite3_bind_int64(stmt_, column, value), "bind store integer");
        }
        void number(int column, double value) {
            check(db_, sqlite3_bind_double(stmt_, column, value), "bind store number");
        }
        void coordinate(int column, std::optional<double> value) {
            if (value) number(column, *value);
            else check(db_, sqlite3_bind_null(stmt_, column), "bind unknown receiver coordinate");
        }
        void text(int column, const std::string& value) {
            check(db_, sqlite3_bind_text64(stmt_, column, value.data(), value.size(), SQLITE_STATIC, SQLITE_UTF8),
                  "bind store text");
        }
        bool next() {
            const auto rc = sqlite3_step(stmt_);
            if (rc == SQLITE_ROW) return true;
            check(db_, rc, "read store", SQLITE_DONE);
            return false;
        }
        void write() {
            check(db_, sqlite3_step(stmt_), "write store", SQLITE_DONE);
            check(db_, sqlite3_reset(stmt_), "reset store statement");
        }
        int64_t integer(int column) const { return sqlite3_column_int64(stmt_, column); }
        std::string text(int column) const {
            const auto* value = sqlite3_column_text(stmt_, column);
            if (!value) throw std::runtime_error(std::string("read store text: ") + sqlite3_errmsg(db_));
            return {reinterpret_cast<const char*>(value), size_t(sqlite3_column_bytes(stmt_, column))};
        }
    private:
        sqlite3* db_;
        sqlite3_stmt* stmt_;
    };

private:
    sqlite3* db_;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_;
};
} // namespace

struct Store::Impl {
    explicit Impl(const std::filesystem::path& path) : db(open_database(path)) {}

    Database db;
    Statement read_history{db.get(), R"sql(
        SELECT receiver_id, mode, dial_hz, utc, seconds, messages, stations, failed
        FROM observations WHERE utc BETWEEN ?1 AND ?2 ORDER BY utc DESC, seq DESC LIMIT ?3
    )sql"};
    Statement insert_observation{db.get(), R"sql(
        INSERT INTO observations(receiver_id, mode, dial_hz, utc, seconds, messages, stations, failed)
        VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
    )sql"};
    Statement trim_observations{db.get(), "DELETE FROM observations WHERE seq <= ?1 OR utc < ?2"};
    Statement insert_report{db.get(), R"sql(
        INSERT INTO reports(receiver_id, receiver_name, source, latitude, longitude,
                            mode, utc_tick, dial_hz, audio_hz, rf_hz, dt_seconds, text)
        VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?8 + ?9, ?10, ?11)
    )sql"};
    Statement trim_reports{db.get(), "DELETE FROM reports WHERE seq <= ?1"};
    Statement read_setting{db.get(), "SELECT value FROM settings WHERE key = ?1"};
    Statement write_setting{db.get(), R"sql(
        INSERT INTO settings(key, value) VALUES (?1, ?2)
        ON CONFLICT(key) DO UPDATE SET value = excluded.value
    )sql"};
};

Store::Store(const std::filesystem::path& db) : impl_(std::make_unique<Impl>(db)) {}
Store::~Store() = default;

std::vector<HistoryEntry> Store::history(int64_t now) {
    Statement::Use read(impl_->read_history);
    read.integer(1, oldest_history(now));
    read.integer(2, now);
    read.integer(3, history_limit);
    std::vector<HistoryEntry> rows;
    while (read.next()) {
        rows.push_back({read.text(0), Mode(read.integer(1)), int(read.integer(2)), read.integer(3),
                        int(read.integer(4)), int(read.integer(5)), int(read.integer(6)), read.integer(7) != 0});
    }
    return rows;
}

void Store::observe(const HistoryEntry& entry) {
    auto* db = impl_->db.get();
    Transaction tx(db);
    Statement::Use insert(impl_->insert_observation);
    insert.text(1, entry.id);
    insert.integer(2, int(entry.mode));
    insert.integer(3, entry.dial);
    insert.integer(4, entry.utc);
    insert.integer(5, entry.seconds);
    insert.integer(6, entry.messages);
    insert.integer(7, entry.stations);
    insert.integer(8, entry.failed);
    insert.write();

    // Rowid ranges avoid counting or scanning the retained rows on every insert.
    Statement::Use trim(impl_->trim_observations);
    trim.integer(1, sqlite3_last_insert_rowid(db) - history_limit);
    trim.integer(2, oldest_history(entry.utc));
    trim.write();
    tx.commit();
}

void Store::log(const Candidate& pair, Mode mode, int64_t tick, const Messages& messages) {
    const auto& receiver = pair.receiver;
    if (receiver.source == Source::Replay || messages.empty()) return;

    auto* db = impl_->db.get();
    Transaction tx(db);
    Statement::Use insert(impl_->insert_report);
    insert.text(1, receiver.id);
    insert.text(2, receiver.name);
    insert.integer(3, int(receiver.source));
    insert.coordinate(4, receiver.lat);
    insert.coordinate(5, receiver.lon);
    insert.integer(6, int(mode));
    insert.integer(7, tick);
    insert.integer(8, pair.dial);
    for (const auto& message : messages) {
        insert.number(9, message.hz);
        insert.number(10, message.dt);
        insert.text(11, message.text);
        insert.write();
    }
    Statement::Use trim(impl_->trim_reports);
    trim.integer(1, sqlite3_last_insert_rowid(db) - report_limit);
    trim.write();
    tx.commit();
}

std::string Store::get(const std::string& key, const std::string& fallback) {
    Statement::Use read(impl_->read_setting);
    read.text(1, key);
    return read.next() ? read.text(0) : fallback;
}

void Store::set(const std::string& key, const std::string& value) {
    Statement::Use write(impl_->write_setting);
    write.text(1, key);
    write.text(2, value);
    write.write();
}

} // namespace zdx
