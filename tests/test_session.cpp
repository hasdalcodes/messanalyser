// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/scene/session_fsm.h"

using namespace ma;

namespace {

SessionParams P() {
    SessionParams p;
    p.arrive_s = 10;
    p.leave_s = 60;
    p.cleaning_s = 300;
    p.count_drop_s = 10;
    p.staff_min_s = 2;
    return p;
}

// Drive the FSM at 1 Hz from t0 to t1 (exclusive) with a constant observation.
void run(TableSession &s, double t0, double t1, int guests, bool staff,
         std::vector<SessionEvent> &ev) {
    for (double t = t0; t < t1; t += 1.0)
        s.update(t, guests, staff, ev);
}

int count_type(const std::vector<SessionEvent> &ev, SessionEventType ty) {
    int n = 0;
    for (auto &e : ev)
        n += e.type == ty;
    return n;
}

} // namespace

TEST(passer_by_is_ignored) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 5, 1, false, ev);  // 5 s < arrive_s
    run(s, 5, 20, 0, false, ev);
    CHECK(ev.empty());
    CHECK(s.state() == TableState::Free);
}

TEST(arrival_is_backdated) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 100, 115, 2, false, ev);
    CHECK(s.state() == TableState::Occupied);
    CHECK_EQ(count_type(ev, SessionEventType::Arrived), 1);
    CHECK_NEAR(ev[0].t, 100, 1e-9);
    CHECK_EQ(ev[0].count, 2);
    CHECK_NEAR(s.dwell(130), 30, 1e-9);
}

TEST(short_absence_keeps_session) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 20, 2, false, ev);
    run(s, 20, 50, 0, false, ev);  // 30 s < leave_s
    CHECK(s.state() == TableState::Vacating);
    run(s, 50, 60, 2, false, ev);
    CHECK(s.state() == TableState::Occupied);
    CHECK_EQ(count_type(ev, SessionEventType::Left), 0);
    CHECK_NEAR(s.dwell(60), 60, 1e-9);  // session start unchanged
}

TEST(leave_then_auto_clean) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 100, 3, false, ev);
    run(s, 100, 170, 0, false, ev);
    CHECK(s.state() == TableState::NeedsCleaning);
    CHECK_EQ(count_type(ev, SessionEventType::Left), 1);
    for (auto &e : ev)
        if (e.type == SessionEventType::Left) {
            CHECK_NEAR(e.t, 100, 1e-9);      // left when the table became empty
            CHECK_NEAR(e.value, 100, 1e-9);  // duration 0..100
            CHECK_EQ(e.count, 3);
        }
    run(s, 170, 401, 0, false, ev);
    CHECK(s.state() == TableState::Free);
    CHECK_EQ(count_type(ev, SessionEventType::Cleaned), 1);
}

TEST(staff_visit_cleans_table) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 30, 2, false, ev);
    run(s, 30, 95, 0, false, ev);
    CHECK(s.state() == TableState::NeedsCleaning);
    run(s, 95, 100, 0, true, ev);
    CHECK(s.state() == TableState::Free);
}

TEST(count_rises_at_once) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 20, 2, false, ev);
    run(s, 20, 23, 3, false, ev);  // the 3 s mode reaches 3 within 2 samples
    CHECK_EQ(count_type(ev, SessionEventType::CountChanged), 1);
    CHECK_EQ(s.stable_count(), 3);
}

TEST(count_drop_is_held) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 20, 4, false, ev);
    CHECK_EQ(s.stable_count(), 4);
    run(s, 20, 28, 3, false, ev);   // one guest missed for 8 s < count_drop_s
    run(s, 28, 40, 4, false, ev);
    CHECK_EQ(count_type(ev, SessionEventType::CountChanged), 0);
    CHECK_EQ(s.stable_count(), 4);
    // A brief empty frame inside a dip does not restart the drop timer.
    run(s, 40, 45, 3, false, ev);
    s.update(45, 0, false, ev);
    run(s, 46, 60, 3, false, ev);   // 3 for 20 s: the drop is taken
    CHECK_EQ(count_type(ev, SessionEventType::CountChanged), 1);
    CHECK_EQ(s.stable_count(), 3);
    for (auto &e : ev)
        if (e.type == SessionEventType::CountChanged)
            CHECK(e.t >= 40 + 10 && e.t <= 40 + 10 + 3);  // drop timer + 3 s mode lag
}

TEST(staff_wait_times) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 120, 2, false, ev);   // arrived at 0
    run(s, 120, 125, 2, true, ev);  // waiter at 120
    run(s, 125, 300, 2, false, ev);
    run(s, 300, 301, 2, true, ev);  // 1 s: too short to count
    run(s, 301, 400, 2, false, ev);
    run(s, 400, 405, 2, true, ev);  // second visit at 400
    std::vector<SessionEvent> visits;
    for (auto &e : ev)
        if (e.type == SessionEventType::StaffVisit)
            visits.push_back(e);
    CHECK_EQ(int(visits.size()), 2);
    if (visits.size() == 2) {
        CHECK_NEAR(visits[0].t, 120, 1e-9);
        CHECK_NEAR(visits[0].value, 120, 1e-9);
        CHECK(visits[0].first);
        CHECK_NEAR(visits[1].value, 280, 1e-9);
        CHECK(!visits[1].first);
    }
    CHECK_NEAR(s.first_wait(), 120, 1e-9);
    CHECK_NEAR(*s.since_staff(410), 10, 1e-9);
}

TEST(new_party_at_uncleaned_table) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 30, 2, false, ev);
    run(s, 30, 95, 0, false, ev);
    CHECK(s.state() == TableState::NeedsCleaning);
    run(s, 95, 110, 4, false, ev);
    CHECK(s.state() == TableState::Occupied);
    CHECK_EQ(count_type(ev, SessionEventType::Arrived), 2);
    CHECK_EQ(s.stable_count(), 4);
}

TEST(operator_reset) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 30, 2, false, ev);
    s.reset(30, ev);
    CHECK(s.state() == TableState::Free);
    CHECK_EQ(count_type(ev, SessionEventType::Left), 1);
}

TEST(dropping_hint_while_held) {
    TableSession s(P());
    std::vector<SessionEvent> ev;
    run(s, 0, 20, 4, false, ev);
    CHECK_EQ(s.dropping_to(), 0);
    run(s, 20, 25, 3, false, ev);  // lower count waiting out count_drop_s
    CHECK_EQ(s.stable_count(), 4);
    CHECK_EQ(s.dropping_to(), 3);
    run(s, 25, 28, 4, false, ev);  // back: no hint
    CHECK_EQ(s.dropping_to(), 0);
    run(s, 28, 45, 3, false, ev);  // the drop is taken
    CHECK_EQ(s.stable_count(), 3);
    CHECK_EQ(s.dropping_to(), 0);
}
