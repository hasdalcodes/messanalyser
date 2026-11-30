// SPDX-License-Identifier: BSD-2-Clause
#include "staff_scorer.h"

#include "../core/log.h"

#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect/aruco_detector.hpp>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace ma {

namespace {

// H-S-V histogram: hue alone is meaningless for black/white/grey uniforms,
// so value and saturation are binned too.
const int kChannels[] = {0, 1, 2};
const int kBins[] = {18, 8, 8};
const float kHRange[] = {0, 180}, kSRange[] = {0, 256}, kVRange[] = {0, 256};
const float *kRanges[] = {kHRange, kSRange, kVRange};
constexpr int kPatch = 9;  // px (analysis resolution) sampled per click

bool aruco_dict(const std::string &name, int &out) {
    static const std::pair<const char *, int> table[] = {
        {"4X4_50", cv::aruco::DICT_4X4_50},     {"4X4_100", cv::aruco::DICT_4X4_100},
        {"4X4_250", cv::aruco::DICT_4X4_250},   {"4X4_1000", cv::aruco::DICT_4X4_1000},
        {"5X5_50", cv::aruco::DICT_5X5_50},     {"5X5_100", cv::aruco::DICT_5X5_100},
        {"5X5_250", cv::aruco::DICT_5X5_250},   {"5X5_1000", cv::aruco::DICT_5X5_1000},
        {"6X6_50", cv::aruco::DICT_6X6_50},     {"6X6_100", cv::aruco::DICT_6X6_100},
        {"6X6_250", cv::aruco::DICT_6X6_250},   {"6X6_1000", cv::aruco::DICT_6X6_1000},
        {"ARUCO_ORIGINAL", cv::aruco::DICT_ARUCO_ORIGINAL},
    };
    for (auto &[n, v] : table)
        if (name == n)
            return out = v, true;
    return false;
}

cv::Rect clip(const Rect &r, cv::Size sz) {
    cv::Rect cr(int(r.x), int(r.y), int(std::ceil(r.w)), int(std::ceil(r.h)));
    return cr & cv::Rect(0, 0, sz.width, sz.height);
}

} // namespace

StaffScorer::StaffScorer(const StaffParams &p) : p_(p) {
    int dict;
    if (p_.aruco_fps > 0 && p_.w_badge > 0) {
        if (aruco_dict(p_.aruco_dict, dict))
            aruco_ = std::make_unique<cv::aruco::ArucoDetector>(
                cv::aruco::getPredefinedDictionary(dict), cv::aruco::DetectorParameters());
        else
            LOGW("staff: unknown aruco_dict '%s'; badge detection off", p_.aruco_dict.c_str());
    }
}

StaffScorer::~StaffScorer() = default;

bool StaffScorer::is_staff(int id) const {
    auto it = st_.find(id);
    return it != st_.end() && it->second.staff;
}

float StaffScorer::score(int id) const {
    auto it = st_.find(id);
    return it == st_.end() ? 0.f : float(it->second.ema);
}

double StaffScorer::uniform_signal(const cv::Mat &prob, const Rect &box) const {
    // Torso: 20-60 % of the height, central 60 % of the width.
    Rect torso{box.x + box.w * 0.2f, box.y + box.h * 0.2f, box.w * 0.6f, box.h * 0.4f};
    cv::Rect r = clip(torso, prob.size());
    if (r.area() < 4)
        return -1;
    double m = cv::mean(prob(r))[0] / 255.0;
    return std::clamp(m / std::max(0.01f, p_.uniform_match), 0.0, 1.0);
}

void StaffScorer::update(double t, const std::vector<Track> &tracks, const cv::Mat &bgr,
                         const cv::Mat &gray_full, const std::vector<Polygon> &staff_zones,
                         bool anchor_center) {
    const float sx = 1.f / bgr.cols, sy = 1.f / bgr.rows;

    if (has_uniform() && p_.w_uniform > 0) {
        cv::cvtColor(bgr, hsv_, cv::COLOR_BGR2HSV);
        cv::calcBackProject(&hsv_, 1, kChannels, hist_, prob_, kRanges);
    }

    // Badge search on the full-resolution luma at a low rate.
    if (aruco_ && !gray_full.empty() && t - last_aruco_t_ >= 1.0 / p_.aruco_fps) {
        last_aruco_t_ = t;
        std::vector<std::vector<cv::Point2f>> corners;
        std::vector<int> ids;
        aruco_->detectMarkers(gray_full, corners, ids);
        for (size_t i = 0; i < ids.size(); ++i) {
            if (!p_.aruco_ids.empty() &&
                std::find(p_.aruco_ids.begin(), p_.aruco_ids.end(), ids[i]) == p_.aruco_ids.end())
                continue;
            cv::Point2f c(0, 0);
            for (auto &q : corners[i])
                c += q * 0.25f;
            Point n{c.x / gray_full.cols, c.y / gray_full.rows};
            for (const auto &tk : tracks) {
                Rect b{tk.box.x * sx, tk.box.y * sy, tk.box.w * sx, tk.box.h * sy};
                if (n.x >= b.x && n.x <= b.x + b.w && n.y >= b.y && n.y <= b.y + b.h) {
                    st_[tk.id].badge_until = t + p_.badge_hold_s;
                    break;
                }
            }
        }
    }

    std::unordered_set<int> alive;
    for (const auto &tk : tracks) {
        alive.insert(tk.id);
        if (tk.missed > 0)
            continue;  // not observed this frame: keep the label as is
        State &s = st_[tk.id];

        StaffSignals sig;
        const float h = std::max(1.f, tk.box.h);
        bool standing = tk.box.h / std::max(1.f, tk.box.w) > p_.standing_aspect;
        bool moving = std::hypot(tk.velocity.x, tk.velocity.y) / h > p_.moving_speed;
        sig.heuristic = 0.6 * standing + 0.4 * moving;
        if (!prob_.empty() && has_uniform())
            sig.uniform = uniform_signal(prob_, tk.box);

        Rect nb{tk.box.x * sx, tk.box.y * sy, tk.box.w * sx, tk.box.h * sy};
        Point a = anchor_center ? nb.center() : nb.foot();
        for (const auto &z : staff_zones)
            if (point_in_polygon(z, a))
                s.zone = true;  // sticky for the track's lifetime
        sig.zone = s.zone;
        sig.badge = t < s.badge_until;

        s.raw = float(fuse_staff_signals(p_, sig));
        double alpha = s.last_t < 0 ? 1.0 : 1.0 - std::exp(-(t - s.last_t) / p_.smoothing_s);
        s.ema += alpha * (s.raw - s.ema);
        s.last_t = t;
        s.staff = s.staff ? s.ema > p_.off : s.ema >= p_.on;
    }
    std::erase_if(st_, [&](const auto &kv) { return !alive.count(kv.first); });
}

bool StaffScorer::sample_uniform(const cv::Mat &bgr, Point p, std::string &err) {
    int cx = int(p.x * bgr.cols), cy = int(p.y * bgr.rows);
    cv::Rect r = cv::Rect(cx - kPatch / 2, cy - kPatch / 2, kPatch, kPatch) &
                 cv::Rect(0, 0, bgr.cols, bgr.rows);
    if (r.area() < 9)
        return err = "click is outside the picture", false;
    cv::Mat hsv;
    cv::cvtColor(bgr(r), hsv, cv::COLOR_BGR2HSV);
    cv::calcHist(&hsv, 1, kChannels, cv::Mat(), hist_acc_, 3, kBins, kRanges, true,
                 !hist_acc_.empty());
    cv::normalize(hist_acc_, hist_, 0, 255, cv::NORM_MINMAX);
    return save_uniform(err);
}

void StaffScorer::clear_uniform() {
    hist_.release();
    hist_acc_.release();
    prob_.release();
    unlink(p_.uniform_file.c_str());
}

bool StaffScorer::save_uniform(std::string &err) const {
    try {
        cv::FileStorage fs(p_.uniform_file, cv::FileStorage::WRITE);
        fs << "hist_acc" << hist_acc_;
        return true;
    } catch (const cv::Exception &e) {
        err = e.what();
        return false;
    }
}

bool StaffScorer::load_uniform(std::string &err) {
    if (access(p_.uniform_file.c_str(), R_OK) != 0)
        return true;
    try {
        cv::FileStorage fs(p_.uniform_file, cv::FileStorage::READ);
        fs["hist_acc"] >> hist_acc_;
        if (hist_acc_.dims != 3 || hist_acc_.type() != CV_32F) {
            hist_acc_.release();
            err = p_.uniform_file + ": not a uniform histogram";
            return false;
        }
        cv::normalize(hist_acc_, hist_, 0, 255, cv::NORM_MINMAX);
        return true;
    } catch (const cv::Exception &e) {
        err = e.what();
        return false;
    }
}

} // namespace ma
