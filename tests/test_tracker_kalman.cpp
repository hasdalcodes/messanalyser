// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/vision/kalman.h"
#include "../src/vision/tracker.h"

#include <cmath>

using namespace ma;

namespace {

TrackerParams params() {
    TrackerParams p;
    p.min_hits = 2;
    p.max_missed = 10;
    p.iou_threshold = 0.3f;
    p.high_score = 0.5f;
    p.low_score = 0.1f;
    return p;
}

} // namespace

TEST(kalman_follows_constant_motion) {
    BoxKalman kf;
    kf.init({0, 0, 40, 100});
    for (int i = 1; i <= 20; ++i) {
        kf.predict();
        kf.update({float(i * 10), 0, 40, 100});
    }
    kf.predict();  // should land near x = 210
    CHECK_NEAR(kf.box().x, 210, 3);
    CHECK_NEAR(kf.velocity_per_step().x, 10, 1);
    CHECK_NEAR(kf.box().h, 100, 1);
}

TEST(kalman_trackers_keep_ids_for_parallel_walkers) {
    for (const char *name : {"sort", "bytetrack"}) {
        auto tr = make_tracker(name, params());
        CHECK(tr != nullptr);
        int id_a = -1, id_b = -1;
        bool stable = true;
        for (int f = 0; f < 40; ++f) {
            std::vector<Detection> d{{{float(10 + f * 4), 0, 40, 100}, 0.9f},
                                     {{float(500 - f * 4), 200, 40, 100}, 0.9f}};
            if (f % 3 == 0)
                std::swap(d[0], d[1]);
            for (auto &t : tr->update(d, f * 0.125)) {
                int &slot = t.box.y < 100 ? id_a : id_b;
                if (slot < 0)
                    slot = t.id;
                stable &= t.id == slot;
            }
        }
        CHECK(stable);
        CHECK(id_a != id_b && id_a > 0 && id_b > 0);
        CHECK_EQ(int(tr->tracks().size()), 2);
    }
}

TEST(kalman_trackers_recover_after_gap) {
    for (const char *name : {"sort", "bytetrack"}) {
        auto tr = make_tracker(name, params());
        int id = -1;
        for (int f = 0; f < 10; ++f)
            for (auto &t : tr->update({{{float(100 + f * 5), 50, 40, 100}, 0.9f}}, f * 0.1))
                id = t.id;
        for (int f = 10; f < 14; ++f)  // occluded for 4 updates
            tr->update({}, f * 0.1);
        // Reappears where constant motion predicts it.
        const auto &ts = tr->update({{{float(100 + 14 * 5), 50, 40, 100}, 0.9f}}, 1.4);
        CHECK_EQ(int(ts.size()), 1);
        if (!ts.empty()) {
            CHECK_EQ(ts[0].id, id);
            CHECK_EQ(ts[0].missed, 0);
        }
    }
}

TEST(bytetrack_low_score_keeps_track_but_never_spawns) {
    auto tr = make_tracker("bytetrack", params());
    int id = -1;
    for (int f = 0; f < 5; ++f)
        for (auto &t : tr->update({{{100, 100, 40, 100}, 0.9f}}, f * 0.1))
            id = t.id;
    // Partly occluded: only a weak detection, but the track stays matched.
    for (int f = 5; f < 10; ++f) {
        const auto &ts = tr->update({{{101, 100, 40, 100}, 0.2f}}, f * 0.1);
        CHECK_EQ(int(ts.size()), 1);
        if (!ts.empty()) {
            CHECK_EQ(ts[0].id, id);
            CHECK_EQ(ts[0].missed, 0);
        }
    }
    // A weak detection far from any track does not create a new track.
    const auto &ts = tr->update({{{101, 100, 40, 100}, 0.9f}, {{400, 300, 40, 100}, 0.2f}}, 1.0);
    CHECK_EQ(int(ts.size()), 1);
}

TEST(sort_velocity_in_pixels_per_second) {
    auto tr = make_tracker("sort", params());
    for (int f = 0; f < 30; ++f)
        tr->update({{{float(f * 10), 0, 40, 100}, 0.9f}}, f * 0.1);  // 100 px/s
    CHECK_NEAR(tr->tracks()[0].velocity.x, 100, 10);
    CHECK_NEAR(tr->tracks()[0].velocity.y, 0, 5);
}
