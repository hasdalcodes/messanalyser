// SPDX-License-Identifier: BSD-2-Clause
// Staff vs guest classification per track by weighted fusion of four signals:
//
//   heuristic  standing (tall box) and/or moving fast        two-sided, always available
//   uniform    torso colour matches the learned uniform      two-sided, once learned
//   zone       track has been inside a staff-only zone       positive-only (sticky)
//   badge      an ArUco marker was seen on the person        positive-only (held badge_hold_s)
//
// score = sum(w_i * s_i) / sum(w_i) over the signals available for the track,
// smoothed with an EMA, then hysteresis (on/off thresholds) gives the label.
// "Positive-only" signals only count when present: a hidden badge or a staff
// member who has not passed the kitchen yet is not evidence of being a guest.
#pragma once

#include "../core/config.h"
#include "tracker.h"

#include <opencv2/core.hpp>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace cv::aruco {
class ArucoDetector;
}

namespace ma {

struct StaffSignals {
    double heuristic = 0;  // always available
    double uniform = -1;   // < 0 = unavailable
    bool zone = false;
    bool badge = false;
};

// Pure fusion step (unit-tested): returns the raw (unsmoothed) score in [0, 1].
double fuse_staff_signals(const StaffParams &p, const StaffSignals &s);

class StaffScorer {
public:
    StaffScorer(const StaffParams &p);
    ~StaffScorer();

    // Once per analysis frame. `bgr`: analysis frame (tracks are in its
    // pixels). `gray_full`: full-resolution luma for the badge search (may be
    // empty). `staff_zones`: normalised polygons. `anchor_center`: use the box
    // centre instead of the foot point for zone membership.
    void update(double t, const std::vector<Track> &tracks, const cv::Mat &bgr,
                const cv::Mat &gray_full, const std::vector<Polygon> &staff_zones,
                bool anchor_center);

    bool is_staff(int track_id) const;
    float score(int track_id) const;

    // Uniform colour learning (click-to-sample). `p` is normalised.
    bool sample_uniform(const cv::Mat &bgr, Point p, std::string &err);
    void clear_uniform();
    bool has_uniform() const { return !hist_.empty(); }
    bool load_uniform(std::string &err);  // from p.uniform_file; missing file is fine

private:
    double uniform_signal(const cv::Mat &hsv, const Rect &box) const;
    bool save_uniform(std::string &err) const;

    struct State {
        double ema = 0;
        double last_t = -1;
        bool staff = false;
        bool zone = false;
        double badge_until = -1;
        float raw = 0;
    };

    StaffParams p_;
    std::unordered_map<int, State> st_;
    cv::Mat hist_;        // H-S-V histogram of the uniform (CV_32F, 3-D), normalised to 0..255
    cv::Mat hist_acc_;    // accumulated raw counts
    cv::Mat hsv_, prob_;
    std::unique_ptr<cv::aruco::ArucoDetector> aruco_;
    double last_aruco_t_ = -1e9;
};

} // namespace ma
