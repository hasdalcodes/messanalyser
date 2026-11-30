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
