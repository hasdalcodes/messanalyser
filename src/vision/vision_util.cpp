// SPDX-License-Identifier: BSD-2-Clause
// Dependency-free vision helpers (unit-tested without OpenCV/ncnn linked).
#include "detector.h"
#include "staff_scorer.h"
#include "tracker.h"

#include <algorithm>

namespace ma {

std::vector<Detection> nms(std::vector<Detection> dets, float iou_threshold, float contain) {
    std::sort(dets.begin(), dets.end(),
              [](const Detection &a, const Detection &b) { return a.score > b.score; });
    std::vector<Detection> keep;
    std::vector<char> dead(dets.size(), 0);
    for (size_t i = 0; i < dets.size(); ++i) {
        if (dead[i])
            continue;
        keep.push_back(dets[i]);
        for (size_t j = i + 1; j < dets.size(); ++j)
            if (!dead[j] && (iou(dets[i].box, dets[j].box) > iou_threshold ||
                             (contain > 0 && contained_in(dets[j].box, dets[i].box) >= contain)))
                dead[j] = 1;
    }
    return keep;
}

std::vector<Rect> zoom_regions(const std::vector<Polygon> &tables, float margin, float up,
                               float aspect) {
    std::vector<Rect> rs;
    for (const auto &poly : tables) {
        Rect b = polygon_bounds(poly);
        if (b.w <= 0 || b.h <= 0)
            continue;
        float x0 = b.x - margin * b.w, x1 = b.x + b.w + margin * b.w;
        float y0 = b.y - up * b.h, y1 = b.y + b.h + margin * b.h;
        if ((x1 - x0) * aspect < y1 - y0) {  // at least as wide as tall, in pixels
            float cx = (x0 + x1) / 2, half = (y1 - y0) / aspect / 2;
            x0 = cx - half;
            x1 = cx + half;
        }
        x0 = std::max(0.f, x0); y0 = std::max(0.f, y0);
        x1 = std::min(1.f, x1); y1 = std::min(1.f, y1);
        if (x1 > x0 && y1 > y0)
            rs.push_back({x0, y0, x1 - x0, y1 - y0});
    }
    // Merge overlapping regions into their bounding box, but only when that box
    // is no bigger than the two apart (a merged crop is magnified less).
    for (bool merged = true; merged;) {
        merged = false;
        for (size_t i = 0; i < rs.size() && !merged; ++i)
            for (size_t j = i + 1; j < rs.size() && !merged; ++j)
                if (intersection_area(rs[i], rs[j]) > 0) {
                    float x0 = std::min(rs[i].x, rs[j].x), y0 = std::min(rs[i].y, rs[j].y);
                    float x1 = std::max(rs[i].x + rs[i].w, rs[j].x + rs[j].w);
                    float y1 = std::max(rs[i].y + rs[i].h, rs[j].y + rs[j].h);
                    if ((x1 - x0) * (y1 - y0) > rs[i].area() + rs[j].area())
                        continue;
                    rs[i] = {x0, y0, x1 - x0, y1 - y0};
                    rs.erase(rs.begin() + j);
                    merged = true;
                }
    }
    return rs;
}

std::vector<Detection> map_crop_detections(const std::vector<Detection> &dets, int crop_w,
                                           int crop_h, const Rect &region, int frame_w,
                                           int frame_h, float edge_px) {
    std::vector<Detection> out;
    if (crop_w <= 0 || crop_h <= 0)
        return out;
    // Within 2 camera pixels of the frame edge counts as the edge (crops are
    // aligned to the chroma subsampling).
    const float ex = 2 * region.w / crop_w, ey = 2 * region.h / crop_h;
    const bool at_l = region.x <= ex, at_t = region.y <= ey;
    const bool at_r = region.x + region.w >= 1 - ex, at_b = region.y + region.h >= 1 - ey;
    const float sx = region.w * frame_w / crop_w, sy = region.h * frame_h / crop_h;
    for (const auto &d : dets) {
        const Rect &b = d.box;
        if ((!at_l && b.x <= edge_px) || (!at_t && b.y <= edge_px) ||
            (!at_r && b.x + b.w >= crop_w - edge_px) || (!at_b && b.y + b.h >= crop_h - edge_px))
            continue;
        out.push_back({{region.x * frame_w + b.x * sx, region.y * frame_h + b.y * sy, b.w * sx,
                        b.h * sy},
                       d.score});
    }
    return out;
}

double fuse_staff_signals(const StaffParams &p, const StaffSignals &s) {
    double num = p.w_heuristic * s.heuristic, den = p.w_heuristic;
    if (s.uniform >= 0) {
        num += p.w_uniform * s.uniform;
        den += p.w_uniform;
    }
    if (s.zone) {  // positive-only signals: count only when present
        num += p.w_zone;
        den += p.w_zone;
    }
    if (s.badge) {
        num += p.w_badge;
        den += p.w_badge;
    }
    return den > 0 ? num / den : 0;
}

} // namespace ma

namespace ma {

std::vector<int> DuplicateMerger::update(const std::vector<Track> &tracks, const TrackerParams &p) {
    std::vector<int> drop;
    if (p.merge_frames <= 0) {
        streak_.clear();
        return drop;
    }
    std::map<std::pair<int, int>, int> next;
    for (size_t i = 0; i < tracks.size(); ++i) {
        const Track &a = tracks[i];
        if (a.missed > 0)
            continue;  // only tracks matched in this update
        for (size_t j = i + 1; j < tracks.size(); ++j) {
            const Track &b = tracks[j];
            if (b.missed > 0)
                continue;
            if (iou(a.box, b.box) < p.merge_iou && containment(a.box, b.box) < p.merge_contain)
                continue;
            const bool a_older = a.first_seen < b.first_seen ||
                                 (a.first_seen == b.first_seen && a.id < b.id);
            const std::pair<int, int> key = a_older ? std::pair{a.id, b.id} : std::pair{b.id, a.id};
            auto it = streak_.find(key);
            int n = (it == streak_.end() ? 0 : it->second) + 1;
            if (n >= p.merge_frames)
                drop.push_back(key.second);
            else
                next[key] = n;
        }
    }
    streak_ = std::move(next);
    std::sort(drop.begin(), drop.end());
    drop.erase(std::unique(drop.begin(), drop.end()), drop.end());
    return drop;
}

} // namespace ma
