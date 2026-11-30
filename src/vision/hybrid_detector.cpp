// SPDX-License-Identifier: BSD-2-Clause
// Hybrid detector: the classical detector runs on every analysis frame and
// acts as a motion sensor; the CNN runs on the full frame when there is
// motion inside a table zone (at most hybrid.max_cnn_fps) and at least every
// hybrid.refresh_s, so still, seated people stay counted. Between CNN runs
// it reports "no new observation", and the tracker keeps the last boxes.
#include "classical_detector.h"
#include "cnn_detector.h"

#include <opencv2/core.hpp>

#include <cstdio>
#include <deque>

namespace ma {

namespace {

class HybridDetector final : public Detector {
public:
    HybridDetector(const CameraConfig &cfg, float min_score)
        : p_(cfg.hybrid), classical_(cfg.classical), cnn_(cfg.cnn, min_score) {}

    bool load(const std::string &models_dir, std::string &err) { return cnn_.load(models_dir, err); }

    std::optional<std::vector<Detection>> detect(const cv::Mat &bgr, double t) override {
        classical_.detect(bgr, t);
        const cv::Mat fg = classical_.debug_mask();
        int motion;
        if (!tables_.empty() && tables_.size() == fg.size()) {
            cv::bitwise_and(fg, tables_, tmp_);
            motion = cv::countNonZero(tmp_);
        } else {
            motion = cv::countNonZero(fg);
        }
        const double since = t - last_cnn_;
        const bool periodic = since >= p_.refresh_s;
        const bool triggered = motion >= p_.min_motion_px && since >= 1.0 / p_.max_cnn_fps;
        if (!periodic && !triggered)
            return std::nullopt;
        last_cnn_ = t;
        runs_.push_back(t);
        while (!runs_.empty() && t - runs_.front() > 10.0)
            runs_.pop_front();
        return cnn_.detect(bgr, t);
    }

    std::string_view name() const override { return "hybrid"; }
    std::string status() const override {
        char b[64];
        if (cnn_.zoom_runs() > 0)
            snprintf(b, sizeof b, "hybrid · cnn %.1f/s %.0f ms (+%d zoom)", runs_.size() / 10.0,
                     cnn_.last_ms(), cnn_.zoom_runs());
        else
            snprintf(b, sizeof b, "hybrid · cnn %.1f/s %.0f ms", runs_.size() / 10.0, cnn_.last_ms());
        return b;
    }
    cv::Mat debug_mask() const override { return classical_.debug_mask(); }
    void set_reference(const cv::Mat &bgr) override { classical_.set_reference(bgr); }
    void set_ignore_mask(const cv::Mat &m) override { classical_.set_ignore_mask(m); }
    void set_tables_mask(const cv::Mat &m) override { tables_ = m; }
    void set_zoom(std::vector<Rect> regions, CropFn crop) override {
        cnn_.set_zoom(std::move(regions), std::move(crop));
    }

private:
    HybridParams p_;
    ClassicalDetector classical_;
    CnnDetector cnn_;
    cv::Mat tables_, tmp_;
    double last_cnn_ = -1e9;
    std::deque<double> runs_;
};

} // namespace

std::unique_ptr<Detector> make_detector(const CameraConfig &cfg, const std::string &models_dir,
                                        std::string &err) {
    // ByteTrack consumes low-confidence detections in its second pass.
    const float min_score = cfg.tracker == "bytetrack"
                                ? std::min(cfg.cnn.score_threshold, cfg.tracker_params.low_score)
                                : cfg.cnn.score_threshold;
    if (cfg.detector == "classical")
        return std::make_unique<ClassicalDetector>(cfg.classical);
    if (cfg.detector == "cnn") {
        auto d = std::make_unique<CnnDetector>(cfg.cnn, min_score);
        return d->load(models_dir, err) ? std::move(d) : nullptr;
    }
    if (cfg.detector == "hybrid") {
        auto d = std::make_unique<HybridDetector>(cfg, min_score);
        return d->load(models_dir, err) ? std::move(d) : nullptr;
    }
    err = "unknown detector " + cfg.detector;
    return nullptr;
}

} // namespace ma
