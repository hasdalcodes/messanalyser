// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/store/queries.h"
#include "../src/store/sqlite_store.h"
#include "../src/web/json.h"

#include <unistd.h>

using namespace ma;

TEST(json_writer_nesting_and_escaping) {
    JsonWriter j;
    j.begin_object()
        .kv("name", "T1 \"booth\"\n")
        .kv("n", 3)
        .kv("x", 0.25)
        .kv("ok", true)
        .key("list")
        .begin_array()
        .value(1)
        .value("a")
        .begin_object()
        .end_object()
        .end_array()
        .key("none")
        .null()
        .end_object();
    CHECK(j.str() ==
          R"({"name":"T1 \"booth\"\n","n":3,"x":0.25,"ok":true,"list":[1,"a",{}],"none":null})");
}

TEST(queries_events_and_day_stats) {
    char path[] = "/tmp/ma-q-XXXXXX";
    close(mkstemp(path));
    unlink(path);
    const int64_t day = 1'800'000'000'000;  // arbitrary day start
    const int64_t h = 3600 * 1000;
    {
        SqliteStore w;
        std::string err;
        CHECK(w.open(path, err));
        w.consume({
            {day + 1 * h, "cam1", "T1", "arrived", 2, 0, ""},
            {day + 1 * h + 60000, "cam1", "T1", "staff_visit", 2, 60, "first"},
            {day + 1 * h + 600000, "cam1", "T1", "staff_visit", 2, 540, ""},
            {day + 2 * h, "cam1", "T1", "left", 3, 3600, ""},
            {day + 3 * h, "cam1", "T1", "arrived", 4, 0, ""},
            {day + 3 * h + 120000, "cam1", "T1", "staff_visit", 4, 120, "first"},
            {day + 4 * h, "cam1", "T1", "left", 4, 1800, ""},
            {day + 5 * h, "cam1", "T2", "arrived", 2, 0, ""},
            {day + 1 * h, "cam1", "", "occupancy", 1, 2, ""},
            {day + 1 * h + 300000, "cam1", "", "occupancy", 2, 2, ""},
            {day - h, "cam1", "T1", "arrived", 1, 0, ""},  // previous day
        });
    }
    Queries q;
    std::string err;
    CHECK(q.open(path, err));

    DayStats d = q.day(day);
    CHECK_EQ(d.turns, 3);
    CHECK_NEAR(d.avg_dwell_s, 2700, 1e-6);       // (3600 + 1800) / 2
    CHECK_NEAR(d.avg_first_wait_s, 90, 1e-6);    // (60 + 120) / 2; repeat visits excluded
    CHECK_NEAR(d.occupancy[1], 0.75, 1e-6);      // (1 + 2) / (2 + 2)
    CHECK(d.occupancy[0] < 0);                   // no data
    CHECK_EQ(int(d.tables.size()), 2);
    for (auto &t : d.tables)
        if (t.table == "T1") {
            CHECK_EQ(t.turns, 2);
            CHECK_EQ(t.max_party, 4);
        }

    int64_t total = 0;
    EventQuery eq;
    eq.from_ms = day;
    eq.to_ms = day + 24 * h;
    eq.limit = 3;
    auto rows = q.events(eq, total);
    CHECK_EQ(int(total), 8);  // occupancy samples excluded, previous day excluded
    CHECK_EQ(int(rows.size()), 3);
    CHECK(rows[0].table == "T2");  // newest first
    eq.type = "left";
    eq.limit = 100;
    rows = q.events(eq, total);
    CHECK_EQ(int(total), 2);
    unlink(path);
}
