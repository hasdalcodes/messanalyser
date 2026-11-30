// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/scene/alerts.h"

using namespace ma;

namespace {

struct Capture : EventSink {
    std::vector<Event> got;
    void consume(const std::vector<Event> &b) override { got.insert(got.end(), b.begin(), b.end()); }
};

TableView seated(const std::string &id, double dwell, std::optional<double> since_staff, bool visited) {
    TableView t;
    t.id = t.name = id;
    t.state = TableState::Occupied;
    t.count = 2;
    t.dwell = dwell;
    t.since_staff = since_staff;
    t.staff_visited = visited;
    return t;
}

int count(const std::vector<Event> &ev, const std::string &type) {
    int n = 0;
    for (auto &e : ev)
        n += e.type == type;
    return n;
}

} // namespace

TEST(alerts_raise_ack_clear) {
    EventBus bus;
    Capture cap;
    bus.add_sink(&cap);
    bus.start();
    AlertManager am(bus, nullptr);
    CameraConfig cam;
    cam.id = "c1";
    cam.alerts.wait_first_s = 300;
    cam.alerts.wait_repeat_s = 900;
    cam.alerts.long_stay_s = 7200;

    // 4 min after arrival, no staff: nothing yet.
    std::vector<TableView> t{seated("T1", 240, 240, false)};
    CHECK(am.update_tables(cam, t, {}).empty());
    CHECK_EQ(int(t[0].alerts), 0);

    // 5 min: waiting_for_staff raised, flagged unacknowledged.
    t = {seated("T1", 300, 300, false)};
    auto raised = am.update_tables(cam, t, {});
    CHECK_EQ(int(raised.size()), 1);
    CHECK(raised[0].type == AlertType::WaitingForStaff);
    CHECK_EQ(int(t[0].alerts_unacked), 1);

    // Still true: not raised again.
    t = {seated("T1", 320, 320, false)};
    CHECK(am.update_tables(cam, t, {}).empty());

    // Acknowledge: still active, no longer unacknowledged.
    CHECK(am.acknowledge(raised[0].id, "alice"));
    CHECK(!am.acknowledge(9999, "alice"));
    t = {seated("T1", 330, 330, false)};
    am.update_tables(cam, t, {});
    CHECK_EQ(int(t[0].alerts), 1);
    CHECK_EQ(int(t[0].alerts_unacked), 0);

    // Staff visit: clears. Next limit is wait_repeat_s since that visit.
    t = {seated("T1", 340, 0, true)};
    am.update_tables(cam, t, {});
    CHECK(am.active().empty());
    t = {seated("T1", 1000, 600, true)};
    CHECK(am.update_tables(cam, t, {}).empty());
    t = {seated("T1", 1300, 900, true)};
    CHECK_EQ(int(am.update_tables(cam, t, {}).size()), 1);

    // Per-table override: long stay at 1000 s for T1 only.
    AlertParams ov = cam.alerts;
    ov.long_stay_s = 1000;
    t = {seated("T1", 1300, 0, true), seated("T2", 1300, 0, true)};
    auto r2 = am.update_tables(cam, t, {{"T1", ov}});
    CHECK_EQ(int(r2.size()), 1);
    CHECK(r2[0].table == "T1" && r2[0].type == AlertType::LongStay);

    // Table deleted from the zones: its alerts clear.
    t = {seated("T2", 1300, 0, true)};
    am.update_tables(cam, t, {});
    CHECK(am.active().empty());

    // Camera offline after offline_s, cleared on reconnect.
    cam.alerts.offline_s = 30;
    am.update_camera(cam, false, 100.0);
    am.update_camera(cam, false, 120.0);
    CHECK(am.active().empty());
    am.update_camera(cam, false, 131.0);
    CHECK_EQ(int(am.active().size()), 1);
    am.update_camera(cam, true, 140.0);
    CHECK(am.active().empty());

    bus.stop();
    CHECK_EQ(count(cap.got, "alert_raised"), 4);
    CHECK_EQ(count(cap.got, "alert_cleared"), 4);
    CHECK_EQ(count(cap.got, "alert_ack"), 1);
}

TEST(alerts_needs_cleaning_and_disabled) {
    EventBus bus;
    bus.start();
    AlertManager am(bus, nullptr);
    CameraConfig cam;
    cam.id = "c1";
    cam.alerts.cleaning_s = 300;
    TableView t;
    t.id = t.name = "T9";
    t.state = TableState::NeedsCleaning;
    t.cleaning_for = 299;
    std::vector<TableView> v{t};
    CHECK(am.update_tables(cam, v, {}).empty());
    v[0].cleaning_for = 301;
    CHECK_EQ(int(am.update_tables(cam, v, {}).size()), 1);
    cam.alerts.enabled = false;  // disabling clears
    am.update_tables(cam, v, {});
    CHECK(am.active().empty());
    bus.stop();
}
