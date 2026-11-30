// SPDX-License-Identifier: BSD-2-Clause
// Centroid tracker: tracks are matched to detections by centre distance
// (normalised by box size) with optimal Hungarian assignment. A constant-
// velocity prediction is used for the match, but no Kalman filter.
#include "tracker.h"

#include <algorithm>
#include <cmath>

namespace ma {

namespace {

class CentroidTracker final : public Tracker {
public:
    explicit CentroidTracker(const TrackerParams &p) : p_(p) {}

    const std::vector<Track> &update(const std::vector<Detection> &dets, double now) override {
        const int nt = int(tracks_.size()), nd = int(dets.size());

        // Predicted centres.
        std::vector<Point> pred(nt);
        for (int i = 0; i < nt; ++i) {
            const Track &t = tracks_[i];
            double dt = now - t.last_seen;
            Point c = t.box.center();
            pred[i] = {float(c.x + t.velocity.x * dt), float(c.y + t.velocity.y * dt)};
        }

        // Cost = distance / mean box diagonal, so the threshold is scale-free.
        std::vector<float> cost(size_t(nt) * nd);
        for (int i = 0; i < nt; ++i) {
            for (int j = 0; j < nd; ++j) {
                Point dc = dets[j].box.center();
                float dx = dc.x - pred[i].x, dy = dc.y - pred[i].y;
                const Rect &a = tracks_[i].box, &b = dets[j].box;
                float diag = 0.5f * (std::hypot(a.w, a.h) + std::hypot(b.w, b.h));
                cost[size_t(i) * nd + j] = std::hypot(dx, dy) / std::max(diag, 1.f);
            }
        }
        std::vector<int> assign = hungarian(cost, nt, nd, p_.max_dist);

        std::vector<char> det_used(nd, 0);
        for (int i = 0; i < nt; ++i) {
            Track &t = tracks_[i];
            int j = assign[i];
            if (j < 0) {
                ++t.missed;
                continue;
            }
            det_used[j] = 1;
            double dt = now - t.last_seen;
            Point oc = t.box.center(), nc = dets[j].box.center();
            if (dt > 1e-6) {
                // Exponential smoothing of the velocity estimate.
                float vx = float((nc.x - oc.x) / dt), vy = float((nc.y - oc.y) / dt);
                t.velocity = {0.6f * t.velocity.x + 0.4f * vx, 0.6f * t.velocity.y + 0.4f * vy};
            }
            t.box = dets[j].box;
            t.score = dets[j].score;
            t.last_seen = now;
            t.missed = 0;
            ++t.hits;
            if (t.hits >= p_.min_hits)
                t.confirmed = true;
        }

        std::erase_if(tracks_, [&](const Track &t) { return t.missed > p_.max_missed; });

        for (int j = 0; j < nd; ++j) {
            if (det_used[j])
                continue;
            Track t;
            t.id = next_id_++;
            t.box = dets[j].box;
            t.score = dets[j].score;
            t.hits = 1;
            t.first_seen = t.last_seen = now;
            t.confirmed = p_.min_hits <= 1;
            tracks_.push_back(t);
        }
        auto drop = merger_.update(tracks_, p_);
        std::erase_if(tracks_, [&](const Track &t) {
            return std::binary_search(drop.begin(), drop.end(), t.id);
        });
        return tracks_;
    }

    const std::vector<Track> &tracks() const override { return tracks_; }
    std::string_view name() const override { return "centroid"; }

private:
    TrackerParams p_;
    DuplicateMerger merger_;
    std::vector<Track> tracks_;
    int next_id_ = 1;
};

} // namespace

std::unique_ptr<Tracker> make_kalman_tracker(std::string_view name, const TrackerParams &p);

std::unique_ptr<Tracker> make_tracker(std::string_view name, const TrackerParams &p) {
    if (name == "centroid")
        return std::make_unique<CentroidTracker>(p);
    return make_kalman_tracker(name, p);  // sort | bytetrack | nullptr
}

} // namespace ma
