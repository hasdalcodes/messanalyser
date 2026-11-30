// SPDX-License-Identifier: BSD-2-Clause
// Pluggable person detector: classical (background subtraction), cnn
// (ncnn + NanoDet-Plus) or hybrid (classical motion gating the CNN).
#pragma once

#include "../core/config.h"
#include "tracker.h"

#include <opencv2/core.hpp>

#include <functional>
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
    // Zoom pass (per-table `zoom` flag): `regions` are normalised (0..1) crop
    // rectangles; `crop` returns one of them as BGR at camera resolution (empty
    // Mat on failure) and narrows `norm` to the exact area returned. Only
    // CNN-based detectors use it. Called on zone changes.
    using CropFn = std::function<cv::Mat(Rect &norm)>;
    virtual void set_zoom(std::vector<Rect> regions, CropFn crop) {}
};

// Returns nullptr and sets `err` if the detector cannot be created (e.g. a
// missing model file).
std::unique_ptr<Detector> make_detector(const CameraConfig &cfg, const std::string &models_dir,
                                        std::string &err);

// Greedy non-maximum suppression (highest score first). A box is dropped when
// its IoU with a kept box exceeds `iou_threshold`, or when at least `contain`
// of its own area lies inside a kept box (nested duplicates; 0 = off).
std::vector<Detection> nms(std::vector<Detection> dets, float iou_threshold, float contain = 0.f);

// Crop regions for the zoom pass: each zoomed table's bounds widened by
// `margin` x its width on both sides and x its height below, extended upward
// by `up` x its height (seated people stick out above the table), made at
// least as wide as tall, clamped to the frame. Overlapping regions are merged
// when the merged crop is no bigger than the two apart.
// All normalised (0..1).
// `aspect` = frame width / height (the width rule is in pixels).
std::vector<Rect> zoom_regions(const std::vector<Polygon> &tables, float margin, float up,
                               float aspect);

// Maps detections from a crop (pixels of a `crop_w` x `crop_h` image showing
// normalised `region`) to analysis-frame pixels (`frame_w` x `frame_h`).
// Boxes within `edge_px` crop pixels of a crop border are dropped (half-cut
// people), unless that border is the frame edge.
std::vector<Detection> map_crop_detections(const std::vector<Detection> &dets, int crop_w,
                                           int crop_h, const Rect &region, int frame_w,
                                           int frame_h, float edge_px = 2.f);

} // namespace ma
