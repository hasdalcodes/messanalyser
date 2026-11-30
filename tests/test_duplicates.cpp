// SPDX-License-Identifier: BSD-2-Clause
// Duplicate-detection countermeasures: containment NMS, track merging, count
// smoothing (mode over a window) and the per-table seat cap.
#include "test.h"
#include "../src/scene/overlay_text.h"
#include "../src/scene/session_fsm.h"
#include "../src/scene/zone.h"
#include "../src/viewer/protocol.h"
#include "../src/vision/detector.h"
#include "../src/vision/tracker.h"

#include <unistd.h>

using namespace ma;
using namespace ma::view;

TEST(nms_containment_drops_nested_box) {
    // A torso box inside a full-body box: IoU 0.3 (passes plain NMS), but
    // 100 % of the small box lies inside the big one.
    std::vector<Detection> d{{{0, 0, 40, 100}, 0.6f}, {{5, 10, 30, 40}, 0.4f}};
    CHECK_EQ(int(nms(d, 0.5f).size()), 2);         // old behaviour
    CHECK_EQ(int(nms(d, 0.5f, 0.7f).size()), 1);   // containment on
    CHECK_NEAR(nms(d, 0.5f, 0.7f)[0].score, 0.6, 1e-6);
}

TEST(nms_containment_keeps_neighbours) {
    // Side-by-side guests overlapping by a third of their width.
    std::vector<Detection> d{{{0, 0, 30, 60}, 0.6f}, {{20, 0, 30, 60}, 0.5f}};
    CHECK_EQ(int(nms(d, 0.5f, 0.7f).size()), 2);
    // A bigger, lower-scoring box around a smaller one is kept: only the box
    // that lies inside is suppressed.
    std::vector<Detection> e{{{5, 10, 30, 40}, 0.6f}, {{0, 0, 40, 100}, 0.4f}};
    CHECK_EQ(int(nms(e, 0.5f, 0.7f).size()), 2);
}

namespace {

Track mk(int id, Rect b, double first, int missed = 0) {
    Track t;
    t.id = id;
    t.box = b;
    t.first_seen = first;
    t.missed = missed;
    return t;
}

TrackerParams merge_params() {
    TrackerParams p;
    p.merge_iou = 0.6f;
    p.merge_contain = 0.8f;
    p.merge_frames = 3;
    return p;
}

} // namespace

TEST(merger_drops_younger_after_n_frames) {
    DuplicateMerger m;
    auto p = merge_params();
    std::vector<Track> ts{mk(7, {0, 0, 40, 100}, 1.0), mk(3, {4, 10, 30, 50}, 2.0)};
    CHECK(m.update(ts, p).empty());
    CHECK(m.update(ts, p).empty());
    auto drop = m.update(ts, p);
    CHECK_EQ(int(drop.size()), 1);
    if (!drop.empty())
        CHECK_EQ(drop[0], 3);  // seen later => younger, despite the lower id
}

TEST(merger_streak_resets) {
    DuplicateMerger m;
    auto p = merge_params();
    std::vector<Track> dup{mk(1, {0, 0, 40, 100}, 1), mk(2, {2, 2, 38, 96}, 2)};
    std::vector<Track> apart{mk(1, {0, 0, 40, 100}, 1), mk(2, {200, 0, 40, 100}, 2)};
    m.update(dup, p);
    m.update(dup, p);
    CHECK(m.update(apart, p).empty());  // people passing each other
    CHECK(m.update(dup, p).empty());
    CHECK(m.update(dup, p).empty());
    CHECK_EQ(int(m.update(dup, p).size()), 1);
    // A lost (unmatched) track never counts.
    DuplicateMerger m2;
    std::vector<Track> lost{mk(1, {0, 0, 40, 100}, 1), mk(2, {2, 2, 38, 96}, 2, 1)};
    for (int i = 0; i < 5; ++i)
        CHECK(m2.update(lost, p).empty());
    // merge_frames 0 = off.
    p.merge_frames = 0;
    DuplicateMerger m3;
    for (int i = 0; i < 5; ++i)
        CHECK(m3.update(dup, p).empty());
}

TEST(trackers_merge_persistent_duplicates) {
    for (const char *name : {"centroid", "sort", "bytetrack"}) {
        TrackerParams p;
        p.min_hits = 1;
        p.high_score = 0.3f;
        p.low_score = 0.1f;
        auto tr = make_tracker(name, p);
        CHECK(tr != nullptr);
        // One person; from frame 3 the detector also emits a nested box that
        // NMS let through. It becomes its own track, then gets merged.
        size_t n = 0;
        int first_id = -1;
        for (int f = 0; f < 12; ++f) {
            std::vector<Detection> d{{{100, 100, 40, 100}, 0.6f}};
            if (f >= 3)
                d.push_back({{102, 104, 36, 90}, 0.5f});
            auto &ts = tr->update(d, f * 0.2);
            if (f == 0)
                first_id = ts.empty() ? -1 : ts[0].id;
            n = ts.size();
        }
        CHECK_EQ(int(n), 1);
        CHECK_EQ(tr->tracks()[0].id, first_id);  // the older id survives
    }
}

namespace {

SessionParams sp(double window, int seats = 0) {
    SessionParams p;
    p.arrive_s = 2;
    p.leave_s = 60;
    p.count_drop_s = 2;
    p.count_window_s = window;
    p.seats = seats;
    return p;
}

} // namespace

TEST(count_mode_ignores_spikes) {
    // 4 guests, with a duplicate box every third analysis frame (5 fps).
    for (double window : {0.0, 3.0}) {
        TableSession s(sp(window));
        std::vector<SessionEvent> ev;
        for (int i = 0; i < 200; ++i)
            s.update(i * 0.2, (i % 3 == 0) ? 5 : 4, false, ev);
        int max_reported = 0;
        for (auto &e : ev)
            if (e.type == SessionEventType::Arrived || e.type == SessionEventType::CountChanged)
                max_reported = std::max(max_reported, e.count);
        if (window > 0) {
            CHECK_EQ(s.stable_count(), 4);
            CHECK_EQ(max_reported, 4);
        } else {
            CHECK_EQ(max_reported, 5);  // without smoothing the arrival takes the spike
        }
    }
}

TEST(count_mode_follows_real_change) {
    TableSession s(sp(3.0));
    std::vector<SessionEvent> ev;
    for (int i = 0; i < 100; ++i)
        s.update(i * 0.2, 2, false, ev);
    for (int i = 100; i < 200; ++i)
        s.update(i * 0.2, 3, false, ev);  // a third guest joins and stays
    CHECK_EQ(s.stable_count(), 3);
    // A single empty frame does not drop the count to 0 while someone is seen.
    s.update(40.0, 0, false, ev);
    s.update(40.2, 3, false, ev);
    CHECK_EQ(s.stable_count(), 3);
}

TEST(seat_cap_clamps_and_flags) {
    TableSession s(sp(3.0, 4));
    std::vector<SessionEvent> ev;
    for (int i = 0; i < 100; ++i)
        s.update(i * 0.2, 6, false, ev);
    CHECK_EQ(s.stable_count(), 4);
    CHECK(s.over_seats());
    for (auto &e : ev)
        CHECK(e.count <= 4);
    for (int i = 100; i < 200; ++i)
        s.update(i * 0.2, 3, false, ev);
    CHECK_EQ(s.stable_count(), 3);
    CHECK(!s.over_seats());

    TableView tv;
    tv.name = "T1";
    tv.state = TableState::Occupied;
    tv.count = 4;
    tv.seats = 4;
    tv.over_seats = true;
    CHECK(count_text(tv) == "4+");
    tv.over_seats = false;
    tv.dropping = 3;
    CHECK(count_text(tv) == "4 (3?)");
    CHECK(count_text(tv, true).find('?') == std::string::npos);
    tv.dropping = 0;
    CHECK(count_text(tv) == "4");
    tv.state = TableState::Arriving;
    tv.raw_count = 7;
    CHECK(count_text(tv, true) == "4+");
    CHECK(table_label(tv) == "T1 · arriving (4+)");
}

TEST(seats_persist_in_zones_and_protocol) {
    char path[] = "/tmp/ma-seats-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    {
        ZoneStore s(path);
        TableZone t;
        t.id = "T1";
        t.name = "T1";
        t.seats = 4;
        t.count_drop_s = 20;
        t.poly = {{0.1f, 0.2f}, {0.3f, 0.2f}, {0.3f, 0.4f}};
        s.set("cam1", {t});
        std::string err;
        CHECK(s.save(err));
    }
    ZoneStore r(path);
    std::string err;
    CHECK(r.load(err));
    auto z = r.get("cam1");
    CHECK_EQ(int(z.size()), 1);
    if (!z.empty()) {
        CHECK_EQ(z[0].seats, 4);
        CHECK_NEAR(z[0].count_drop_s, 20, 1e-9);
    }
    unlink(path);

    std::vector<TableZone> back;
    CHECK(decode_zones(encode_zones(z), back));
    CHECK_EQ(int(back.size()), 1);
    if (!back.empty()) {
        CHECK_EQ(back[0].seats, 4);
        CHECK_NEAR(back[0].count_drop_s, 20, 1e-9);
    }

    SceneState st;
    st.camera = "cam1";
    TableView tv;
    tv.id = "T1";
    tv.seats = 4;
    tv.over_seats = true;
    st.tables.push_back(tv);
    SceneState out;
    CHECK(decode_scene(encode_scene(st), out));
    CHECK_EQ(int(out.tables.size()), 1);
    if (!out.tables.empty()) {
        CHECK_EQ(out.tables[0].seats, 4);
        CHECK(out.tables[0].over_seats);
    }
}
