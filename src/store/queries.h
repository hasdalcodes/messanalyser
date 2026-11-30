// SPDX-License-Identifier: BSD-2-Clause
// Read-only queries for the web dashboard (event log, daily statistics).
// Uses its own SQLite connection; WAL mode lets it read while the event-bus
// thread writes.
#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

struct sqlite3;

namespace ma {

struct EventQuery {
    int64_t from_ms = 0;
    int64_t to_ms = std::numeric_limits<int64_t>::max();
    std::string camera, table, type;  // empty = any
    int limit = 100;
    int offset = 0;
};

struct EventRow {
    int64_t id = 0, ts_ms = 0;
    std::string camera, table, type, detail;
    int count = 0;
    double value = 0;
};

struct TableDayStats {
    std::string camera, table;
    int turns = 0;            // parties seated
    double avg_dwell_s = 0;   // over parties that left
    int left = 0;
    int max_party = 0;
    double avg_first_wait_s = 0;  // arrival -> first staff visit
    int waits = 0;
};

struct DayStats {
    std::vector<TableDayStats> tables;
    std::array<double, 24> occupancy{};  // fraction of tables occupied per local hour; < 0 = no data
    int turns = 0;
    double avg_dwell_s = 0;
    double avg_first_wait_s = 0;
};

class Queries {
public:
    ~Queries();
    bool open(const std::string &db_path, std::string &err);
    std::vector<EventRow> events(const EventQuery &q, int64_t &total);
    // Statistics for [day_start_ms, day_start_ms + 24 h).
    DayStats day(int64_t day_start_ms);

private:
    sqlite3 *db_ = nullptr;
};

} // namespace ma
