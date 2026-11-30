// SPDX-License-Identifier: BSD-2-Clause
// Classical person detector: background subtraction -> morphology ->
// connected components -> perspective-scaled person-count estimate per blob.
//
// Two background models (config classical.background):
//  - "mog2" (default): OpenCV MOG2; adapts everywhere, so still people fade
//    into the background after ~history frames.
//  - "selective": running-average background that is NOT updated where
//    foreground is present (only absorbed very slowly there), so people who
//    sit still for an hour stay foreground.
// Both can be seeded with an empty-room reference image, and both honour an
// ignore mask (TVs, windows, mirrors).
#pragma once

#include "detector.h"

#include <opencv2/video/background_segm.hpp>

namespace ma {

class ClassicalDetector final : public Detector {
public:
    explicit ClassicalDetector(const ClassicalParams &p);

    std::optional<std::vector<Detection>> detect(const cv::Mat &bgr, double t) override;
    std::string_view name() const override { return "classical"; }
    cv::Mat debug_mask() const override { return mask_; }
    void set_reference(const cv::Mat &ref) override;
    void set_ignore_mask(const cv::Mat &mask) override { ignore_ = mask; }

private:
    void selective(const cv::Mat &bgr, double t);
    float person_h(float y, float img_h) const;
    std::vector<Detection> blobs_to_people(cv::Size sz);

    ClassicalParams p_;
    cv::Ptr<cv::BackgroundSubtractorMOG2> mog2_;
    cv::Mat bg_, raw_, inv_, mask_, labels_, stats_, centroids_, ignore_;
    double t0_ = 0;
    bool has_ref_ = false;
};

} // namespace ma
