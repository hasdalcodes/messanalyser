// SPDX-License-Identifier: BSD-2-Clause
// CNN person detector: NanoDet-Plus (COCO, class 0 = person) on ncnn, CPU.
#pragma once

#include "detector.h"

#include <memory>

namespace ncnn {
class Net;
}

namespace ma {

class CnnDetector final : public Detector {
public:
    // `min_score`: lowest person confidence reported (lower for ByteTrack).
    CnnDetector(const CnnParams &p, float min_score);
    // Loads (or reuses) the model; false + err if the files are missing/invalid.
    bool load(const std::string &models_dir, std::string &err);

    std::optional<std::vector<Detection>> detect(const cv::Mat &bgr, double t) override;
    std::string_view name() const override { return "cnn"; }
    std::string status() const override;
    double last_ms() const { return last_ms_; }

private:
    CnnParams p_;
    float min_score_;
    std::shared_ptr<ncnn::Net> net_;
    double last_ms_ = 0;
    bool warned_shape_ = false;
};

} // namespace ma
