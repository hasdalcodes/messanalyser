// SPDX-License-Identifier: BSD-2-Clause
// Table auto-suggest.
//
// Occupancy learning (continuous, saved): grid cells occupied by guests for a
// good part (>= 35 %) of the last minute are "being sat in"; that time accumulates in a grid
// (<data_dir>/sitmaps/<camera>.bin) that slowly forgets (30-day half-life),
// so moved tables fade out.
//
// Suggestions (on request, e.g. key A in the zone editor):
//  - clusters of sitting positions -> one zone per table (table + chairs)
//  - table-top contours in the empty-room reference image, if there is one
// Areas already covered by existing zones are skipped.
#pragma once

#include "../core/geometry.h"
#include "zone.h"

#include <opencv2/core.hpp>

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ma {

struct SitObservation {
    int id;
    Point anchor;    // normalised
    float height;    // normalised box height (movement tolerance scales with it)
};

class SitLearner {
public:
    static constexpr int kW = 160, kH = 90;

    SitLearner(std::string camera, std::string dir);

    // Once per analysis step with the guests currently seen.
    void observe(const std::vector<SitObservation> &obs, double t);
    bool load();
    bool save(std::string &err);  // also applies the slow decay
    cv::Mat grid() const;         // copy, CV_32F

    std::vector<Polygon> suggest(const cv::Mat &reference_bgr, const std::vector<TableZone> &existing) const;

    // Building blocks (unit-tested).
    static std::vector<Polygon> from_sits(const cv::Mat &grid);
    static std::vector<Polygon> from_reference(const cv::Mat &bgr);

private:
    cv::Mat presence_;       // ~1-minute moving average of guest presence per cell
    double last_t_ = -1;

    std::string camera_, dir_;
    mutable std::mutex mu_;
    cv::Mat grid_;
    double last_decay_ = -1;
};

} // namespace ma
