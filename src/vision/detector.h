// SPDX-License-Identifier: BSD-2-Clause
// Pluggable person detector: classical (background subtraction), cnn
// (ncnn + NanoDet-Plus) or hybrid (classical motion gating the CNN).
#pragma once

#include "../core/config.h"
#include "tracker.h"

#include <opencv2/core.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ma {

class Detector {
public:
    virtual ~Detector() = default;
    // `bgr` is the analysis-resolution frame; `t` monotonic seconds.
    // std::nullopt = no new observation this frame (hybrid between CNN runs):
    // the caller keeps its tracks as they are instead of treating everyone
    // as missing.
    virtual std::optional<std::vector<Detection>> detect(const cv::Mat &bgr, double t) = 0;
    virtual std::string_view name() const = 0;
    // Short live description for the HUD (e.g. "hybrid · cnn 1.4/s").
    virtual std::string status() const { return std::string(name()); }
    // Optional debug view (foreground mask), analysis resolution, CV_8UC1.
    virtual cv::Mat debug_mask() const { return {}; }
    // Empty-room background (analysis resolution, BGR). Detectors that do not
    // model the background ignore it.
    virtual void set_reference(const cv::Mat &bgr) {}
    // Pixels to never detect in (255 = ignore), analysis resolution, CV_8UC1.
    // Empty = none. The engine additionally drops detections centred there.
    virtual void set_ignore_mask(const cv::Mat &mask) {}
    // Table zones (255 = inside a table), for detectors that gate on motion there.
    virtual void set_tables_mask(const cv::Mat &mask) {}
};

// Returns nullptr and sets `err` if the detector cannot be created (e.g. a
// missing model file).
std::unique_ptr<Detector> make_detector(const CameraConfig &cfg, const std::string &models_dir,
                                        std::string &err);

// Greedy non-maximum suppression (highest score first). A box is dropped when
// its IoU with a kept box exceeds `iou_threshold`, or when at least `contain`
// of its own area lies inside a kept box (nested duplicates; 0 = off).
std::vector<Detection> nms(std::vector<Detection> dets, float iou_threshold, float contain = 0.f);

} // namespace ma
