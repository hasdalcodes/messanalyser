// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/vision/tracker.h"

using namespace ma;

TEST(hungarian_square) {
    // Optimal: r0->c1 (1), r1->c0 (2), r2->c2 (3) = 6; greedy would pick worse.
    std::vector<float> c{4, 1, 3,
                         2, 0.5f, 5,
                         3, 2, 3};
    auto a = hungarian(c, 3, 3, 100);
    CHECK_EQ(a[0], 1);
    CHECK_EQ(a[1], 0);
    CHECK_EQ(a[2], 2);
}

TEST(hungarian_rectangular_and_gated) {
    std::vector<float> c{1, 9,
                         9, 9,
                         9, 2};
    auto a = hungarian(c, 3, 2, 5);
    CHECK_EQ(a[0], 0);
    CHECK_EQ(a[1], -1);  // all costs above gate
    CHECK_EQ(a[2], 1);
    CHECK(hungarian({}, 0, 0, 1).empty());
}

TEST(centroid_ids_stable_for_two_walkers) {
    TrackerParams p;
    p.min_hits = 2;
    auto tr = make_tracker("centroid", p);
    CHECK(tr != nullptr);
    // Two people walking in parallel lanes, 20 px apart vertically, 50x100 boxes.
    int id_a = -1, id_b = -1;
    for (int f = 0; f < 30; ++f) {
        double t = f * 0.1;
        std::vector<Detection> d{{{float(10 + f * 3), 0, 50, 100}, 1},
                                 {{float(400 - f * 3), 150, 50, 100}, 1}};
        if (f % 2)
            std::swap(d[0], d[1]);  // detection order must not matter
        const auto &ts = tr->update(d, t);
        CHECK_EQ(int(ts.size()), 2);
        for (auto &tk : ts) {
            int &slot = tk.box.y < 75 ? id_a : id_b;
            if (slot < 0)
                slot = tk.id;
            CHECK_EQ(tk.id, slot);
        }
    }
    CHECK(id_a != id_b);
}

TEST(centroid_survives_missed_frames_and_expires) {
    TrackerParams p;
    p.min_hits = 1;
    p.max_missed = 3;
    auto tr = make_tracker("centroid", p);
    tr->update({{{100, 100, 40, 80}, 1}}, 0.0);
    int id = tr->tracks()[0].id;
    tr->update({}, 0.1);
    tr->update({}, 0.2);
    tr->update({{{102, 100, 40, 80}, 1}}, 0.3);
    CHECK_EQ(int(tr->tracks().size()), 1);
    CHECK_EQ(tr->tracks()[0].id, id);
    for (int i = 0; i < 4; ++i)
        tr->update({}, 0.4 + i * 0.1);
    CHECK(tr->tracks().empty());
}

TEST(unknown_tracker_name) {
    CHECK(make_tracker("nope", {}) == nullptr);
}
