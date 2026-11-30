// SPDX-License-Identifier: BSD-2-Clause
#include "sqlite_store.h"

#include "../core/clock.h"
#include "../core/log.h"

#include <sqlite3.h>

namespace ma {

namespace {

constexpr const char *kSchema = R"sql(
CREATE TABLE IF NOT EXISTS events (
    id       INTEGER PRIMARY KEY,
    ts_ms    INTEGER NOT NULL,          -- unix epoch milliseconds
    camera   TEXT    NOT NULL,
    table_id TEXT,
    type     TEXT    NOT NULL,
    count    INTEGER NOT NULL DEFAULT 0,
    value    REAL    NOT NULL DEFAULT 0, -- seconds (duration / wait), by type
    detail   TEXT
);
CREATE INDEX IF NOT EXISTS events_ts ON events(ts_ms);
CREATE INDEX IF NOT EXISTS events_table ON events(camera, table_id, ts_ms);
)sql";

} // namespace

SqliteStore::~SqliteStore() {
    sqlite3_finalize(insert_);
    sqlite3_close(db_);
}

bool SqliteStore::exec(const char *sql) {
    char *msg = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
        LOGE("sqlite: %s", msg ? msg : "error");
        sqlite3_free(msg);
        return false;
    }
    return true;
}

bool SqliteStore::open(const std::string &path, std::string &err) {
    if (sqlite3_open_v2(path.c_str(), &db_,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                        nullptr) != SQLITE_OK) {
        err = path + ": " + sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_busy_timeout(db_, 2000);
    if (!exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;") || !exec(kSchema)) {
        err = path + ": schema setup failed";
        return false;
    }
    const char *ins = "INSERT INTO events(ts_ms, camera, table_id, type, count, value, detail) "
                      "VALUES(?,?,?,?,?,?,?)";
    if (sqlite3_prepare_v2(db_, ins, -1, &insert_, nullptr) != SQLITE_OK) {
        err = path + ": " + sqlite3_errmsg(db_);
        return false;
    }
    return true;
}

void SqliteStore::consume(const std::vector<Event> &batch) {
    if (!db_ || batch.empty())
        return;
    // Daily retention, on this (the only writer) thread.
    if (retention_days_ > 0 && wall_ms() - last_prune_ms_ > 24LL * 3600 * 1000) {
        last_prune_ms_ = wall_ms();
        if (int n = prune(retention_days_); n > 0)
            LOGI("retention: removed %d event(s) older than %d days", n, retention_days_);
    }
    exec("BEGIN");
    for (const auto &e : batch) {
        sqlite3_reset(insert_);
        sqlite3_bind_int64(insert_, 1, e.ts_ms);
        sqlite3_bind_text(insert_, 2, e.camera.c_str(), -1, SQLITE_TRANSIENT);
        if (e.table.empty())
            sqlite3_bind_null(insert_, 3);
        else
            sqlite3_bind_text(insert_, 3, e.table.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insert_, 4, e.type.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(insert_, 5, e.count);
        sqlite3_bind_double(insert_, 6, e.value);
        if (e.detail.empty())
            sqlite3_bind_null(insert_, 7);
        else
            sqlite3_bind_text(insert_, 7, e.detail.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(insert_) != SQLITE_DONE)
            LOGE("sqlite insert: %s", sqlite3_errmsg(db_));
    }
    exec("COMMIT");
}

int SqliteStore::prune(int days) {
    if (!db_ || days <= 0)
        return 0;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM events WHERE ts_ms < ?", -1, &st, nullptr) != SQLITE_OK)
        return -1;
    sqlite3_bind_int64(st, 1, wall_ms() - int64_t(days) * 86400000);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? sqlite3_changes(db_) : -1;
}

} // namespace ma
