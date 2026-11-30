// SPDX-License-Identifier: BSD-2-Clause
#include "queries.h"

#include <sqlite3.h>

#include <map>
#include <utility>

namespace ma {

namespace {

struct Stmt {
    sqlite3_stmt *s = nullptr;
    Stmt(sqlite3 *db, const std::string &sql) { sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr); }
    ~Stmt() { sqlite3_finalize(s); }
};

std::string text(sqlite3_stmt *s, int i) {
    const unsigned char *t = sqlite3_column_text(s, i);
    return t ? reinterpret_cast<const char *>(t) : "";
}

} // namespace

Queries::~Queries() { sqlite3_close(db_); }

bool Queries::open(const std::string &path, std::string &err) {
    if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        err = path + ": " + sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_busy_timeout(db_, 2000);
    return true;
}

std::vector<EventRow> Queries::events(const EventQuery &q, int64_t &total) {
    std::string where = " WHERE ts_ms >= ?1 AND ts_ms < ?2";
    if (!q.camera.empty())
        where += " AND camera = ?3";
    if (!q.table.empty())
        where += " AND table_id = ?4";
    if (!q.type.empty())
        where += " AND type = ?5";
    // Occupancy samples are statistics input, not log entries.
    if (q.type != "occupancy")
        where += " AND type != 'occupancy'";

    auto bind = [&](sqlite3_stmt *s) {
        sqlite3_bind_int64(s, 1, q.from_ms);
        sqlite3_bind_int64(s, 2, q.to_ms);
        if (!q.camera.empty())
            sqlite3_bind_text(s, 3, q.camera.c_str(), -1, SQLITE_TRANSIENT);
        if (!q.table.empty())
            sqlite3_bind_text(s, 4, q.table.c_str(), -1, SQLITE_TRANSIENT);
        if (!q.type.empty())
            sqlite3_bind_text(s, 5, q.type.c_str(), -1, SQLITE_TRANSIENT);
    };

    total = 0;
    {
        Stmt c(db_, "SELECT COUNT(*) FROM events" + where);
        if (c.s) {
            bind(c.s);
            if (sqlite3_step(c.s) == SQLITE_ROW)
                total = sqlite3_column_int64(c.s, 0);
        }
    }
    std::vector<EventRow> out;
    Stmt st(db_, "SELECT id, ts_ms, camera, table_id, type, count, value, detail FROM events" +
                     where + " ORDER BY ts_ms DESC, id DESC LIMIT ?6 OFFSET ?7");
    if (!st.s)
        return out;
    bind(st.s);
    sqlite3_bind_int(st.s, 6, q.limit);
    sqlite3_bind_int(st.s, 7, q.offset);
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        EventRow r;
        r.id = sqlite3_column_int64(st.s, 0);
        r.ts_ms = sqlite3_column_int64(st.s, 1);
        r.camera = text(st.s, 2);
        r.table = text(st.s, 3);
        r.type = text(st.s, 4);
        r.count = sqlite3_column_int(st.s, 5);
        r.value = sqlite3_column_double(st.s, 6);
        r.detail = text(st.s, 7);
        out.push_back(std::move(r));
    }
    return out;
}

DayStats Queries::day(int64_t start) {
    const int64_t end = start + 24 * 3600 * 1000LL;
    DayStats d;
    std::map<std::pair<std::string, std::string>, TableDayStats> per;
    auto entry = [&](sqlite3_stmt *s) -> TableDayStats & {
        auto k = std::make_pair(text(s, 0), text(s, 1));
        auto &t = per[k];
        t.camera = k.first;
        t.table = k.second;
        return t;
    };
    auto bind = [&](sqlite3_stmt *s) {
        sqlite3_bind_int64(s, 1, start);
        sqlite3_bind_int64(s, 2, end);
    };

    {
        Stmt s(db_, "SELECT camera, table_id, COUNT(*) FROM events WHERE type = 'arrived' "
                    "AND ts_ms >= ?1 AND ts_ms < ?2 GROUP BY camera, table_id");
        bind(s.s);
        while (s.s && sqlite3_step(s.s) == SQLITE_ROW)
            entry(s.s).turns = sqlite3_column_int(s.s, 2);
    }
    {
        Stmt s(db_, "SELECT camera, table_id, AVG(value), COUNT(*), MAX(count) FROM events "
                    "WHERE type = 'left' AND ts_ms >= ?1 AND ts_ms < ?2 GROUP BY camera, table_id");
        bind(s.s);
        while (s.s && sqlite3_step(s.s) == SQLITE_ROW) {
            auto &t = entry(s.s);
            t.avg_dwell_s = sqlite3_column_double(s.s, 2);
            t.left = sqlite3_column_int(s.s, 3);
            t.max_party = sqlite3_column_int(s.s, 4);
        }
    }
    {
        Stmt s(db_, "SELECT camera, table_id, AVG(value), COUNT(*) FROM events "
                    "WHERE type = 'staff_visit' AND detail = 'first' AND ts_ms >= ?1 AND ts_ms < ?2 "
                    "GROUP BY camera, table_id");
        bind(s.s);
        while (s.s && sqlite3_step(s.s) == SQLITE_ROW) {
            auto &t = entry(s.s);
            t.avg_first_wait_s = sqlite3_column_double(s.s, 2);
            t.waits = sqlite3_column_int(s.s, 3);
        }
    }
    d.occupancy.fill(-1);
    {
        Stmt s(db_, "SELECT (ts_ms - ?1) / 3600000, SUM(count), SUM(value) FROM events "
                    "WHERE type = 'occupancy' AND ts_ms >= ?1 AND ts_ms < ?2 GROUP BY 1");
        bind(s.s);
        while (s.s && sqlite3_step(s.s) == SQLITE_ROW) {
            int h = sqlite3_column_int(s.s, 0);
            double occ = sqlite3_column_double(s.s, 1), tot = sqlite3_column_double(s.s, 2);
            if (h >= 0 && h < 24 && tot > 0)
                d.occupancy[h] = occ / tot;
        }
    }

    double dwell_sum = 0, wait_sum = 0;
    int dwell_n = 0, wait_n = 0;
    for (auto &[k, t] : per) {
        d.turns += t.turns;
        dwell_sum += t.avg_dwell_s * t.left;
        dwell_n += t.left;
        wait_sum += t.avg_first_wait_s * t.waits;
        wait_n += t.waits;
        d.tables.push_back(t);
    }
    d.avg_dwell_s = dwell_n ? dwell_sum / dwell_n : 0;
    d.avg_first_wait_s = wait_n ? wait_sum / wait_n : 0;
    return d;
}

} // namespace ma
