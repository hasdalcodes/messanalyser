// SPDX-License-Identifier: BSD-2-Clause
#include "classical_detector.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>

namespace ma {

ClassicalDetector::ClassicalDetector(const ClassicalParams &p) : p_(p) {
    if (p_.background == "mog2")
        mog2_ = cv::createBackgroundSubtractorMOG2(p_.mog2_history, p_.mog2_var_threshold, true);
}

std::optional<std::vector<Detection>> ClassicalDetector::detect(const cv::Mat &bgr, double t) {
    if (mog2_) {
        // OpenCV's automatic rate starts very fast (1/2n); after seeding from
        // a reference that would absorb seated people within seconds, so use
        // the steady-state rate instead.
        double rate = p_.mog2_learn_rate;
        if (rate < 0 && has_ref_)
            rate = 1.0 / std::max(1, p_.mog2_history);
        mog2_->apply(bgr, raw_, rate);
        cv::threshold(raw_, raw_, 200, 255, cv::THRESH_BINARY);  // drop shadows (127)
    } else {
        selective(bgr, t);
    }
    if (!ignore_.empty() && ignore_.size() == raw_.size())
        raw_.setTo(0, ignore_);

    mask_ = raw_.clone();  // new buffer each frame: published scenes keep theirs
    if (p_.open_px > 1)
        cv::morphologyEx(mask_, mask_, cv::MORPH_OPEN,
                         cv::getStructuringElement(cv::MORPH_ELLIPSE, {p_.open_px, p_.open_px}));
    if (p_.close_px > 1)
        cv::morphologyEx(mask_, mask_, cv::MORPH_CLOSE,
                         cv::getStructuringElement(cv::MORPH_ELLIPSE, {p_.close_px, p_.close_px}));
    return blobs_to_people(bgr.size());
}

void ClassicalDetector::set_reference(const cv::Mat &ref) {
    has_ref_ = true;
    if (mog2_) {
        cv::Mat tmp;
        mog2_->apply(ref, tmp, 1.0);  // learning rate 1 = re-initialise from this image
    } else {
        ref.convertTo(bg_, CV_32FC3);
        t0_ = -1e9;  // no warm-up: the reference already is the background
    }
}

void ClassicalDetector::selective(const cv::Mat &bgr, double t) {
    if (bg_.empty() || bg_.size() != bgr.size()) {
        bgr.convertTo(bg_, CV_32FC3);
        t0_ = t;
    }
    // Foreground = any channel differs by > threshold, minus shadows
    // (uniformly darker with similar chromaticity).
    raw_.create(bgr.size(), CV_8UC1);
    const float thr = float(p_.diff_threshold);
    for (int y = 0; y < bgr.rows; ++y) {
        const uchar *f = bgr.ptr<uchar>(y);
        const float *b = bg_.ptr<float>(y);
        uchar *m = raw_.ptr<uchar>(y);
        for (int x = 0; x < bgr.cols; ++x, f += 3, b += 3) {
            float d0 = f[0] - b[0], d1 = f[1] - b[1], d2 = f[2] - b[2];
            float dmax = std::max({std::fabs(d0), std::fabs(d1), std::fabs(d2)});
            bool fg = dmax > thr;
            if (fg && p_.shadow_suppression) {
                float r0 = (f[0] + 1.f) / (b[0] + 1.f), r1 = (f[1] + 1.f) / (b[1] + 1.f),
                      r2 = (f[2] + 1.f) / (b[2] + 1.f);
                float rmin = std::min({r0, r1, r2}), rmax = std::max({r0, r1, r2});
                if (rmax < 0.92f && rmin > 0.45f && rmax - rmin < 0.12f)
                    fg = false;
            }
            m[x] = fg ? 255 : 0;
        }
    }

    if (t - t0_ < p_.warmup_s) {
        cv::accumulateWeighted(bgr, bg_, std::min(1.0, p_.learn_rate * 10));
        return;
    }
    // Learn the background where nothing is happening...
    cv::bitwise_not(raw_, inv_);
    cv::accumulateWeighted(bgr, bg_, p_.learn_rate, inv_);
    // ...and absorb foreground very slowly, so ghosts (moved chairs, lighting
    // changes) eventually disappear but seated people do not.
    if (p_.fg_learn_rate > 0)
        cv::accumulateWeighted(bgr, bg_, p_.fg_learn_rate, raw_);
}

float ClassicalDetector::person_h(float y, float img_h) const {
    float a = std::clamp(y / img_h, 0.f, 1.f);
    return p_.person_h_top + (p_.person_h_bottom - p_.person_h_top) * a;
}

std::vector<Detection> ClassicalDetector::blobs_to_people(cv::Size sz) {
    std::vector<Detection> out;
    int n = cv::connectedComponentsWithStats(mask_, labels_, stats_, centroids_, 8, CV_32S);
    for (int i = 1; i < n; ++i) {
        const int *s = stats_.ptr<int>(i);
        float x = float(s[cv::CC_STAT_LEFT]), y = float(s[cv::CC_STAT_TOP]);
        float w = float(s[cv::CC_STAT_WIDTH]), h = float(s[cv::CC_STAT_HEIGHT]);
        float area = float(s[cv::CC_STAT_AREA]);

        float ph = person_h(y + h, float(sz.height));
        float pw = ph * p_.person_aspect;
        float person_area = ph * pw * p_.person_fill;
        if (area < p_.min_area_frac * person_area)
            continue;

        int k = std::clamp(int(std::lround(area / person_area)), 1, p_.max_split);
        float conf = std::min(1.f, area / person_area);
        if (k == 1) {
            out.push_back({{x, y, w, h}, conf});
            continue;
        }
        // Split along the dimension that exceeds the single-person shape most.
        bool horizontal = w / pw >= h / ph;
        for (int j = 0; j < k; ++j) {
            Rect r = horizontal ? Rect{x + w * j / k, y, w / k, h} : Rect{x, y + h * j / k, w, h / k};
            out.push_back({r, 1.f});
        }
    }
    return out;
}

} // namespace ma
