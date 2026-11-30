// SPDX-License-Identifier: BSD-2-Clause
// Zoom pass for far tables: crop regions and mapping crop detections back.
#include "test.h"
#include "../src/scene/zone.h"
#include "../src/viewer/protocol.h"
#include "../src/vision/detector.h"

#include <unistd.h>

using namespace ma;
using namespace ma::view;

namespace {

Polygon box(float x, float y, float w, float h) {
    return {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
}

} // namespace

TEST(zoom_region_margins) {
    // Table 0.4..0.5 x 0.4..0.5 on a square frame: 0.05 each side, 0.15 up,
    // 0.05 below -> 0.35..0.55 x 0.25..0.55; 0.2 wide < 0.3 tall -> widened.
    auto r = zoom_regions({box(0.4f, 0.4f, 0.1f, 0.1f)}, 0.5f, 1.5f, 1.f);
    CHECK_EQ(int(r.size()), 1);
    if (!r.empty()) {
        CHECK_NEAR(r[0].y, 0.25, 1e-5);
        CHECK_NEAR(r[0].h, 0.30, 1e-5);
        CHECK_NEAR(r[0].w, 0.30, 1e-5);  // as wide as tall
        CHECK_NEAR(r[0].x + r[0].w / 2, 0.45, 1e-5);
    }
    // On a 2:1 frame the same crop is already wider than tall in pixels.
    auto r2 = zoom_regions({box(0.4f, 0.4f, 0.1f, 0.1f)}, 0.5f, 1.5f, 2.f);
    if (!r2.empty())
        CHECK_NEAR(r2[0].w, 0.20, 1e-5);
}

TEST(zoom_regions_clamp_and_merge) {
    // Two neighbouring tables merge into one crop; a distant one stays apart.
    auto r = zoom_regions({box(0.10f, 0.10f, 0.1f, 0.05f), box(0.22f, 0.10f, 0.1f, 0.05f),
                           box(0.80f, 0.80f, 0.1f, 0.05f)},
                          0.5f, 1.5f, 16.f / 9);
    CHECK_EQ(int(r.size()), 2);
    for (auto &q : r) {
        CHECK(q.x >= 0 && q.y >= 0 && q.x + q.w <= 1 + 1e-6 && q.y + q.h <= 1 + 1e-6);
        for (auto &o : r)
            if (&o != &q)
                CHECK_NEAR(intersection_area(q, o), 0, 1e-9);
    }
    // A table at the top edge is clamped there.
    auto t = zoom_regions({box(0.5f, 0.0f, 0.1f, 0.1f)}, 0.5f, 1.5f, 1.f);
    if (!t.empty())
        CHECK_NEAR(t[0].y, 0, 1e-9);
    CHECK(zoom_regions({}, 0.5f, 1.5f, 1.f).empty());
    // Diagonal neighbours overlap a little, but one crop around both would be
    // larger than the two together: they stay separate.
    auto d = zoom_regions({box(0.3f, 0.4f, 0.1f, 0.1f), box(0.45f, 0.6f, 0.1f, 0.1f)}, 0.5f, 1.5f, 1.f);
    CHECK_EQ(int(d.size()), 2);
    if (d.size() == 2)
        CHECK(intersection_area(d[0], d[1]) > 0);
}

TEST(crop_detections_map_back) {
    // Crop of the region (0.5, 0.5, 0.25, 0.25) at 400x300 px; analysis frame 800x600.
    // Analysis px per crop px: 0.25*800/400 = 0.5 horizontally, 0.25*600/300 = 0.5.
    Rect region{0.5f, 0.5f, 0.25f, 0.25f};
    std::vector<Detection> d{{{100, 100, 40, 80}, 0.6f}};
    auto m = map_crop_detections(d, 400, 300, region, 800, 600);
    CHECK_EQ(int(m.size()), 1);
    if (!m.empty()) {
        CHECK_NEAR(m[0].box.x, 400 + 50, 1e-4);
        CHECK_NEAR(m[0].box.y, 300 + 50, 1e-4);
        CHECK_NEAR(m[0].box.w, 20, 1e-4);
        CHECK_NEAR(m[0].box.h, 40, 1e-4);
        CHECK_NEAR(m[0].score, 0.6, 1e-6);
    }
}

TEST(crop_edge_boxes_dropped_except_at_frame_edge) {
    std::vector<Detection> d{{{0, 100, 40, 80}, 0.6f},     // touches left crop edge
                             {{360, 100, 40, 80}, 0.6f},   // touches right crop edge
                             {{100, 0, 40, 80}, 0.6f},     // touches top crop edge
                             {{100, 220, 40, 80}, 0.6f},   // touches bottom crop edge
                             {{150, 100, 40, 80}, 0.6f}};  // inside
    auto inner = map_crop_detections(d, 400, 300, {0.25f, 0.25f, 0.5f, 0.5f}, 800, 600);
    CHECK_EQ(int(inner.size()), 1);
    // The same crop flush with the frame's top-left: those edges are real.
    auto corner = map_crop_detections(d, 400, 300, {0.f, 0.f, 0.5f, 0.5f}, 800, 600);
    CHECK_EQ(int(corner.size()), 3);
}

TEST(zoom_flag_persists_in_zones_and_protocol) {
    char path[] = "/tmp/ma-zoom-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    {
        ZoneStore s(path);
        TableZone a, b;
        a.id = a.name = "T1";
        a.zoom = true;
        a.poly = box(0.1f, 0.1f, 0.1f, 0.1f);
        b.id = b.name = "T2";
        b.poly = box(0.5f, 0.5f, 0.1f, 0.1f);
        s.set("cam1", {a, b});
        std::string err;
        CHECK(s.save(err));
    }
    ZoneStore r(path);
    std::string err;
    CHECK(r.load(err));
    unlink(path);
    auto z = r.get("cam1");
    CHECK_EQ(int(z.size()), 2);
    if (z.size() == 2) {
        CHECK(z[0].zoom);
        CHECK(!z[1].zoom);
    }
    std::vector<TableZone> back;
    CHECK(decode_zones(encode_zones(z), back));
    if (back.size() == 2) {
        CHECK(back[0].zoom);
        CHECK(!back[1].zoom);
    }
}
