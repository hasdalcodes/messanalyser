// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/core/geometry.h"

using namespace ma;

TEST(point_in_square) {
    Polygon sq{{0, 0}, {10, 0}, {10, 10}, {0, 10}};
    CHECK(point_in_polygon(sq, {5, 5}));
    CHECK(point_in_polygon(sq, {0.1f, 9.9f}));
    CHECK(!point_in_polygon(sq, {-1, 5}));
    CHECK(!point_in_polygon(sq, {5, 11}));
}

TEST(point_in_concave) {
    // "U" shape: the notch (4..6, 5..10) is outside.
    Polygon u{{0, 0}, {10, 0}, {10, 10}, {6, 10}, {6, 5}, {4, 5}, {4, 10}, {0, 10}};
    CHECK(point_in_polygon(u, {2, 8}));
    CHECK(point_in_polygon(u, {8, 8}));
    CHECK(!point_in_polygon(u, {5, 8}));
    CHECK(point_in_polygon(u, {5, 2}));
}

TEST(iou_basic) {
    Rect a{0, 0, 10, 10}, b{5, 0, 10, 10}, c{20, 20, 5, 5};
    CHECK_NEAR(iou(a, a), 1.0, 1e-6);
    CHECK_NEAR(iou(a, b), 50.0 / 150.0, 1e-6);
    CHECK_NEAR(iou(a, c), 0.0, 1e-6);
}

TEST(polygon_bounds_basic) {
    Rect r = polygon_bounds({{3, 4}, {9, 1}, {5, 8}});
    CHECK_NEAR(r.x, 3, 1e-6);
    CHECK_NEAR(r.y, 1, 1e-6);
    CHECK_NEAR(r.w, 6, 1e-6);
    CHECK_NEAR(r.h, 7, 1e-6);
}
