// SPDX-License-Identifier: BSD-2-Clause
// Kalman-filter trackers.
//
// SORT: predict every track, match predictions to detections by IoU
// (Hungarian, gated), update matched tracks, start tracks from leftovers.
//
// ByteTrack-style: like SORT, but detections are split into high- and
// low-confidence sets. High ones are matched first (to tracked and lost
// tracks); still-unmatched tracked tracks then get a second chance against the
// low-confidence detections (partly occluded people), so their IDs survive.
// Only high-confidence detections start new tracks.
#include "kalman.h"
#include "tracker.h"

#include <algorithm>

namespace ma {

namespace {

struct Entry {
    Track t;
    BoxKalman kf;
};

class KalmanTrackerBase : public Tracker {
public:
    explicit KalmanTrackerBase(const TrackerParams &p) : p_(p) {}
    const std::vector<Track> &tracks() const override { return out_; }

protected:
    void predict_all() {
        for (auto &e : entries_) {
            // ByteTrack freezes height velocity for lost tracks.
            e.kf.predict(e.t.missed > 0);
            e.t.box = e.kf.box();
        }
    }

    // Hungarian on (1 - IoU) between entries[ti] and dets[di]; IoU below
    // `min_iou` is never matched. Returns pairs (entry index, det index).
    std::vector<std::pair<int, int>> associate(const std::vector<int> &ti,
                                               const std::vector<Detection> &dets,
                                               const std::vector<int> &di, float min_iou) {
        std::vector<std::pair<int, int>> out;
        if (ti.empty() || di.empty())
            return out;
        const int nt = int(ti.size()), nd = int(di.size());
        std::vector<float> cost(size_t(nt) * nd);
        for (int i = 0; i < nt; ++i)
            for (int j = 0; j < nd; ++j)
                cost[size_t(i) * nd + j] = 1.f - iou(entries_[ti[i]].t.box, dets[di[j]].box);
        auto a = hungarian(cost, nt, nd, 1.f - min_iou);
        for (int i = 0; i < nt; ++i)
            if (a[i] >= 0)
                out.emplace_back(ti[i], di[a[i]]);
        return out;
    }

    void apply_match(Entry &e, const Detection &d, double now) {
        double dt = now - e.t.last_seen;
        e.kf.update(d.box);
        e.t.box = e.kf.box();
        if (dt > 1e-6) {
            // Steps since last match: the KF velocity is per step, and this
            // update closes a gap of (missed + 1) steps of roughly dt / (missed + 1).
            double step = dt / (e.t.missed + 1);
            Point v = e.kf.velocity_per_step();
            e.t.velocity = {float(v.x / step), float(v.y / step)};
        }
        e.t.score = d.score;
        e.t.last_seen = now;
        e.t.missed = 0;
        ++e.t.hits;
        if (e.t.hits >= p_.min_hits)
            e.t.confirmed = true;
    }

    void spawn(const Detection &d, double now) {
        Entry e;
        e.kf.init(d.box);
        e.t.id = next_id_++;
        e.t.box = d.box;
        e.t.score = d.score;
        e.t.hits = 1;
        e.t.first_seen = e.t.last_seen = now;
        e.t.confirmed = p_.min_hits <= 1;
        entries_.push_back(std::move(e));
    }

    void finish() {
        std::erase_if(entries_, [&](const Entry &e) { return e.t.missed > p_.max_missed; });
        out_.clear();
        for (auto &e : entries_)
            out_.push_back(e.t);
        auto drop = merger_.update(out_, p_);
        if (!drop.empty()) {
            auto dead = [&](int id) { return std::binary_search(drop.begin(), drop.end(), id); };
            std::erase_if(entries_, [&](const Entry &e) { return dead(e.t.id); });
            std::erase_if(out_, [&](const Track &t) { return dead(t.id); });
        }
    }

    TrackerParams p_;
    DuplicateMerger merger_;
    std::vector<Entry> entries_;
    std::vector<Track> out_;
    int next_id_ = 1;
};

class SortTracker final : public KalmanTrackerBase {
public:
    using KalmanTrackerBase::KalmanTrackerBase;
    std::string_view name() const override { return "sort"; }

    const std::vector<Track> &update(const std::vector<Detection> &dets, double now) override {
        predict_all();
        std::vector<int> ti(entries_.size()), di(dets.size());
        for (size_t i = 0; i < ti.size(); ++i)
            ti[i] = int(i);
        for (size_t j = 0; j < di.size(); ++j)
            di[j] = int(j);

        std::vector<char> t_used(entries_.size(), 0), d_used(dets.size(), 0);
        for (auto [t, d] : associate(ti, dets, di, p_.iou_threshold)) {
            apply_match(entries_[t], dets[d], now);
            t_used[t] = d_used[d] = 1;
        }
        for (size_t i = 0; i < entries_.size(); ++i)
            if (!t_used[i])
                ++entries_[i].t.missed;
        for (size_t j = 0; j < dets.size(); ++j)
            if (!d_used[j])
                spawn(dets[j], now);
        finish();
        return out_;
    }
};

class ByteTracker final : public KalmanTrackerBase {
public:
    using KalmanTrackerBase::KalmanTrackerBase;
    std::string_view name() const override { return "bytetrack"; }

    const std::vector<Track> &update(const std::vector<Detection> &dets, double now) override {
        predict_all();

        std::vector<int> high, low;
        for (int j = 0; j < int(dets.size()); ++j) {
            if (dets[j].score >= p_.high_score)
                high.push_back(j);
            else if (dets[j].score >= p_.low_score)
                low.push_back(j);
        }
        std::vector<int> tracked, lost, unconfirmed;
        for (int i = 0; i < int(entries_.size()); ++i) {
            const Track &t = entries_[i].t;
            if (!t.confirmed)
                unconfirmed.push_back(i);
            else if (t.missed == 0)
                tracked.push_back(i);
            else
                lost.push_back(i);
        }
        std::vector<char> t_used(entries_.size(), 0), d_used(dets.size(), 0);
        auto take = [&](const std::vector<int> &ti, const std::vector<int> &di, float min_iou) {
            std::vector<int> ft, fd;
            for (int i : ti)
                if (!t_used[i])
                    ft.push_back(i);
            for (int j : di)
                if (!d_used[j])
                    fd.push_back(j);
            for (auto [t, d] : associate(ft, dets, fd, min_iou)) {
                apply_match(entries_[t], dets[d], now);
                t_used[t] = d_used[d] = 1;
            }
        };

        // 1. Tracked + lost tracks against high-confidence detections.
        std::vector<int> pool = tracked;
        pool.insert(pool.end(), lost.begin(), lost.end());
        take(pool, high, p_.iou_threshold);
        // 2. Still-unmatched *tracked* tracks against low-confidence detections.
        take(tracked, low, 0.5f);
        // 3. Unconfirmed tracks against the remaining high-confidence detections.
        take(unconfirmed, high, p_.iou_threshold);

        for (int i = 0; i < int(entries_.size()); ++i) {
            if (t_used[i])
                continue;
            if (!entries_[i].t.confirmed)
                entries_[i].t.missed = p_.max_missed + 1;  // unconfirmed and unmatched: drop
            else
                ++entries_[i].t.missed;
        }
        for (int j : high)
            if (!d_used[j])
                spawn(dets[j], now);
        finish();
        return out_;
    }
};

} // namespace

std::unique_ptr<Tracker> make_kalman_tracker(std::string_view name, const TrackerParams &p) {
    if (name == "sort")
        return std::make_unique<SortTracker>(p);
    if (name == "bytetrack")
        return std::make_unique<ByteTracker>(p);
    return nullptr;
}

} // namespace ma
