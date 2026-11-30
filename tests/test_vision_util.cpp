// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/vision/detector.h"
#include "../src/vision/staff_scorer.h"

using namespace ma;

TEST(nms_keeps_best_of_overlapping_boxes) {
    std::vector<Detection> d{{{0, 0, 10, 20}, 0.4f},
                             {{1, 0, 10, 20}, 0.6f},    // overlaps the first, higher score
                             {{100, 0, 10, 20}, 0.3f}}; // separate person
    auto k = nms(d, 0.5f);
    CHECK_EQ(int(k.size()), 2);
    CHECK_NEAR(k[0].score, 0.6, 1e-6);
    CHECK_NEAR(k[1].box.x, 100, 1e-6);
}

TEST(nms_keeps_people_sitting_close_together) {
    // Two neighbours at a table: IoU ~0.33, below the 0.5 threshold.
    std::vector<Detection> d{{{0, 0, 20, 40}, 0.5f}, {{10, 0, 20, 40}, 0.5f}};
    CHECK_EQ(int(nms(d, 0.5f).size()), 2);
}

TEST(staff_fusion_two_sided_and_positive_only) {
    StaffParams p;  // weights: heuristic 1, uniform 2, zone 3, badge 4
    StaffSignals s;
    s.heuristic = 0;
    CHECK_NEAR(fuse_staff_signals(p, s), 0.0, 1e-9);  // seated, nothing else known
    s.heuristic = 1;
    CHECK_NEAR(fuse_staff_signals(p, s), 1.0, 1e-9);  // only the heuristic, and it says staff

    // A learned uniform that does not match outweighs the heuristic.
    s.uniform = 0;
    CHECK_NEAR(fuse_staff_signals(p, s), 1.0 / 3.0, 1e-9);
    CHECK(fuse_staff_signals(p, s) < p.off);

    // A badge is decisive even for a seated person in the wrong colour.
    s.heuristic = 0;
    s.badge = true;
    CHECK_NEAR(fuse_staff_signals(p, s), 4.0 / 7.0, 1e-9);
    s.zone = true;
    CHECK(fuse_staff_signals(p, s) >= p.on);  // 7/10

    // Missing positive-only signals are not evidence against.
    StaffSignals g;
    g.heuristic = 1;
    g.uniform = 1;
    CHECK_NEAR(fuse_staff_signals(p, g), 1.0, 1e-9);
}

TEST(staff_fusion_disabled_signals) {
    StaffParams p;
    p.w_heuristic = 0;
    p.w_uniform = 0;
    StaffSignals s;
    s.heuristic = 1;
    s.uniform = 1;
    CHECK_NEAR(fuse_staff_signals(p, s), 0.0, 1e-9);  // nothing enabled & present
    s.zone = true;
    CHECK_NEAR(fuse_staff_signals(p, s), 1.0, 1e-9);
}
