// SPDX-License-Identifier: BSD-2-Clause
// SQLite event log (WAL mode). Runs on the event-bus thread.
#pragma once

#include "../core/event_bus.h"

#include <cstdint>
#include <string>

struct sqlite3;
struct sqlite3_stmt;

namespace ma {

class SqliteStore final : public EventSink {
public:
    ~SqliteStore() override;
    bool open(const std::string &path, std::string &err);
    void consume(const std::vector<Event> &batch) override;
    // Deletes events older than `days`; returns rows removed or -1.
    int prune(int days);
    // Prune events older than `days` once a day, on the writer thread.
    void set_retention(int days) { retention_days_ = days; }

private:
    bool exec(const char *sql);

    sqlite3 *db_ = nullptr;
    sqlite3_stmt *insert_ = nullptr;
    int retention_days_ = 0;
    int64_t last_prune_ms_ = 0;
};

} // namespace ma
