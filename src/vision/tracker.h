// SPDX-License-Identifier: BSD-2-Clause
// Pluggable multi-object tracker interface. Implementations: centroid,
// SORT and ByteTrack-style. Selected per camera in config.
#pragma once

#include "../core/geometry.h"

#include <map>
#include <memory>
#include <string_view>
#include <vector>

namespace ma {

struct Detection {
    Rect box;          // in analysis-frame pixels
    float score = 1.f; // detector confidence (classical blobs use 1.0 or a heuristic)
};

struct Track {
    int id = 0;
    Rect box;
    Point velocity;        // px/s, estimated
    float score = 0.f;
    int hits = 0;          // matched updates
    int missed = 0;        // consecutive updates without a match
    double first_seen = 0;
    double last_seen = 0;
    bool confirmed = false; // hits >= min_hits
};

struct TrackerParams {
    int min_hits = 3;         // updates before a track is confirmed
    int max_missed = 15;      // updates without match before a track is dropped
    float max_dist = 1.0f;    // centroid: max match distance, in multiples of box diagonal
    float iou_threshold = 0.3f;     // SORT/ByteTrack
    float high_score = 0.3f;        // ByteTrack first-pass threshold (NanoDet scores run ~0.3-0.7)
    float low_score = 0.15f;        // ByteTrack second-pass threshold
    // Duplicate merging: two tracks matched on `merge_frames` consecutive
    // updates with IoU >= merge_iou or containment >= merge_contain are one
    // person; the younger track is dropped. merge_frames 0 = off.
    float merge_iou = 0.6f;
    float merge_contain = 0.8f;
    int merge_frames = 3;
};

// Finds persistent duplicate tracks. Shared by all trackers.
class DuplicateMerger {
public:
    // Call once per tracker update with the current tracks. Returns the ids of
    // the tracks to drop (the younger of each duplicate pair).
    std::vector<int> update(const std::vector<Track> &tracks, const TrackerParams &p);

private:
    std::map<std::pair<int, int>, int> streak_;  // (older id, younger id) -> frames
};

class Tracker {
public:
    virtual ~Tracker() = default;
    // Update with the detections of one analysis frame at time `now` (seconds).
    virtual const std::vector<Track> &update(const std::vector<Detection> &dets, double now) = 0;
    virtual const std::vector<Track> &tracks() const = 0;
    virtual std::string_view name() const = 0;
};

// Returns nullptr for an unknown name.
std::unique_ptr<Tracker> make_tracker(std::string_view name, const TrackerParams &p);

// Hungarian (Kuhn-Munkres) assignment minimising total cost on an
// rows x cols matrix (row-major). Returns, for each row, the assigned column
// or -1. Pairs whose cost exceeds `max_cost` are left unassigned.
std::vector<int> hungarian(const std::vector<float> &cost, int rows, int cols, float max_cost);

} // namespace ma
