// SPDX-License-Identifier: BSD-2-Clause
// Minimal geometry types, kept independent of OpenCV so the scene/tracking
// core can be unit-tested without any external library.
#pragma once

#include <algorithm>
#include <vector>

namespace ma {

struct Point {
    float x = 0, y = 0;
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;

    float area() const { return std::max(0.f, w) * std::max(0.f, h); }
    Point center() const { return {x + w * 0.5f, y + h * 0.5f}; }
    // Bottom-centre: where an upright person touches the floor/seat.
    Point foot() const { return {x + w * 0.5f, y + h}; }
    // A quarter of the box height up from the bottom: about where a seated
    // person's hips are, so it lands on the table when the feet are hidden
    // below it or stick out in front.
    Point seat() const { return {x + w * 0.5f, y + h * 0.75f}; }
};

// Point of a person box used for zone membership (config `anchor`).
enum class Anchor { Seat, Foot, Center };

inline Point anchor_point(const Rect &b, Anchor a) {
    return a == Anchor::Center ? b.center() : a == Anchor::Foot ? b.foot() : b.seat();
}

inline float intersection_area(const Rect &a, const Rect &b) {
    float x1 = std::max(a.x, b.x), y1 = std::max(a.y, b.y);
    float x2 = std::min(a.x + a.w, b.x + b.w), y2 = std::min(a.y + a.h, b.y + b.h);
    return std::max(0.f, x2 - x1) * std::max(0.f, y2 - y1);
}

inline float iou(const Rect &a, const Rect &b) {
    float inter = intersection_area(a, b);
    float uni = a.area() + b.area() - inter;
    return uni > 0 ? inter / uni : 0.f;
}

// Fraction of `inner`'s area that lies inside `outer` (0..1).
inline float contained_in(const Rect &inner, const Rect &outer) {
    float a = inner.area();
    return a > 0 ? intersection_area(inner, outer) / a : 0.f;
}

// Fraction of the smaller box covered by the other (0..1).
inline float containment(const Rect &a, const Rect &b) {
    float m = std::min(a.area(), b.area());
    return m > 0 ? intersection_area(a, b) / m : 0.f;
}

using Polygon = std::vector<Point>;

// Even-odd ray casting. Points exactly on an edge may fall either way.
inline bool point_in_polygon(const Polygon &poly, Point p) {
    bool inside = false;
    const size_t n = poly.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const Point &a = poly[i], &b = poly[j];
        if ((a.y > p.y) != (b.y > p.y)) {
            float xcross = (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x;
            if (p.x < xcross)
                inside = !inside;
        }
    }
    return inside;
}

inline Rect polygon_bounds(const Polygon &poly) {
    if (poly.empty())
        return {};
    float x0 = poly[0].x, y0 = poly[0].y, x1 = x0, y1 = y0;
    for (const auto &p : poly) {
        x0 = std::min(x0, p.x); y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x); y1 = std::max(y1, p.y);
    }
    return {x0, y0, x1 - x0, y1 - y0};
}

} // namespace ma
