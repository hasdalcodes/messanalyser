// SPDX-License-Identifier: BSD-2-Clause
// NanoDet-Plus inference on ncnn.
//
// Network: input blob "data" (BGR, mean/std normalised), output blob "output"
// of shape [num_points x (80 + 4 * 8)]: per anchor point 80 class scores
// (sigmoid already applied) followed by 4 side distances, each a softmax over
// 8 bins (distribution focal loss). Anchor points are the cells of the stride
// 8/16/32/64 feature maps, in that order, row-major, without a 0.5 offset.
// This matches the official NanoDet-Plus ncnn demo.
#include "cnn_detector.h"

#include "../core/clock.h"
#include "../core/log.h"

#include <ncnn/net.h>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>

namespace ma {

namespace {

constexpr int kNumClasses = 80;
constexpr int kRegBins = 8;  // reg_max + 1
constexpr int kStrides[] = {8, 16, 32, 64};
constexpr float kMean[3] = {103.53f, 116.28f, 123.675f};
constexpr float kNorm[3] = {0.017429f, 0.017507f, 0.017125f};

// Cameras using the same model share one ncnn::Net (weights loaded once).
// ncnn allows concurrent inference with separate Extractors on one Net.
std::mutex g_models_mu;
std::map<std::string, std::weak_ptr<ncnn::Net>> g_models;

std::shared_ptr<ncnn::Net> load_net(const std::string &base, int threads, std::string &err) {
    std::lock_guard lk(g_models_mu);
    if (auto it = g_models.find(base); it != g_models.end())
        if (auto net = it->second.lock())
            return net;
    std::string param = base + ".param", bin = base + ".bin";
    if (access(param.c_str(), R_OK) != 0 || access(bin.c_str(), R_OK) != 0) {
        err = "model files not found: " + param + " / .bin (run tools/fetch-models.sh)";
        return nullptr;
    }
    auto net = std::make_shared<ncnn::Net>();
    net->opt.use_vulkan_compute = false;
    net->opt.num_threads = threads;
    net->opt.lightmode = true;
    if (net->load_param(param.c_str()) != 0 || net->load_model(bin.c_str()) != 0) {
        err = "cannot load model " + base;
        return nullptr;
    }
    g_models[base] = net;
    LOGI("cnn: loaded %s", base.c_str());
    return net;
}

int align32(int v) { return (v + 31) / 32 * 32; }

float dfl_distance(const float *bins) {
    // Softmax over the bins, then the expected bin index.
    float m = *std::max_element(bins, bins + kRegBins);
    float e[kRegBins], sum = 0;
    for (int i = 0; i < kRegBins; ++i)
        sum += (e[i] = std::exp(bins[i] - m));
    float d = 0;
    for (int i = 0; i < kRegBins; ++i)
        d += i * e[i] / sum;
    return d;
}

} // namespace

CnnDetector::CnnDetector(const CnnParams &p, float min_score) : p_(p), min_score_(min_score) {}

bool CnnDetector::load(const std::string &models_dir, std::string &err) {
    net_ = load_net(models_dir + "/" + p_.model, p_.threads, err);
    return net_ != nullptr;
}

std::string CnnDetector::status() const {
    char b[64];
    if (last_zoom_runs_ > 0)
        snprintf(b, sizeof b, "cnn %.0f ms (+%d zoom)", last_ms_, last_zoom_runs_);
    else
        snprintf(b, sizeof b, "cnn %.0f ms", last_ms_);
    return b;
}

std::vector<Detection> CnnDetector::infer(const cv::Mat &bgr) {
    const int w = bgr.cols, h = bgr.rows;
    // Input: fixed width, height follows the frame aspect (multiple of 32);
    // the frame is scaled to fit and padded at the bottom/right.
    const int in_w = p_.input_size;
    const int in_h = std::max(32, align32(int(std::lround(double(in_w) * h / w))));
    const float scale = std::min(float(in_w) / w, float(in_h) / h);
    const int nw = std::max(1, int(std::lround(w * scale))), nh = std::max(1, int(std::lround(h * scale)));

    cv::Mat cont = bgr.isContinuous() ? bgr : bgr.clone();
    ncnn::Mat in = ncnn::Mat::from_pixels_resize(cont.data, ncnn::Mat::PIXEL_BGR, w, h, nw, nh);
    ncnn::Mat padded;
    ncnn::copy_make_border(in, padded, 0, in_h - nh, 0, in_w - nw, ncnn::BORDER_CONSTANT, 0.f);
    padded.substract_mean_normalize(kMean, kNorm);

    // Thread count comes from the Net's options (set when the model is first
    // loaded; cameras sharing a model share that setting).
    ncnn::Extractor ex = net_->create_extractor();
    ex.input("data", padded);
    ncnn::Mat out;
    ex.extract("output", out);

    int expected = 0;
    for (int s : kStrides)
        expected += ((in_w + s - 1) / s) * ((in_h + s - 1) / s);
    if (out.h != expected || out.w != kNumClasses + 4 * kRegBins) {
        if (!warned_shape_) {
            LOGE("cnn: unexpected output %dx%d (expected %dx%d); wrong model?", out.h, out.w,
                 expected, kNumClasses + 4 * kRegBins);
            warned_shape_ = true;
        }
        return {};
    }

    std::vector<Detection> dets;
    int idx = 0;
    for (int s : kStrides) {
        const int fw = (in_w + s - 1) / s, fh = (in_h + s - 1) / s;
        for (int gy = 0; gy < fh; ++gy) {
            for (int gx = 0; gx < fw; ++gx, ++idx) {
                const float *row = out.row(idx);
                const float score = row[0];  // COCO class 0 = person
                if (score < min_score_)
                    continue;
                const float *reg = row + kNumClasses;
                float l = dfl_distance(reg) * s, tp = dfl_distance(reg + kRegBins) * s;
                float r = dfl_distance(reg + 2 * kRegBins) * s, b = dfl_distance(reg + 3 * kRegBins) * s;
                float cx = float(gx * s), cy = float(gy * s);
                float x1 = std::max(0.f, (cx - l) / scale), y1 = std::max(0.f, (cy - tp) / scale);
                float x2 = std::min(float(w), (cx + r) / scale), y2 = std::min(float(h), (cy + b) / scale);
                if (x2 - x1 >= 2 && y2 - y1 >= 2)
                    dets.push_back({{x1, y1, x2 - x1, y2 - y1}, score});
            }
        }
    }
    return dets;
}

std::optional<std::vector<Detection>> CnnDetector::detect(const cv::Mat &bgr, double t) {
    const double t0 = mono_now();
    std::vector<Detection> dets = infer(bgr);
    // Zoom pass: far tables again from camera-resolution crops, so people too
    // small for the full-frame pass are found. Merged by the same NMS.
    last_zoom_runs_ = 0;
    if (crop_)
        for (Rect r : zoom_) {
            cv::Mat c = crop_(r);
            if (c.empty())
                continue;
            auto zd = map_crop_detections(infer(c), c.cols, c.rows, r, bgr.cols, bgr.rows);
            dets.insert(dets.end(), zd.begin(), zd.end());
            ++last_zoom_runs_;
        }
    dets = nms(std::move(dets), p_.nms_iou, p_.containment);
    last_ms_ = (mono_now() - t0) * 1000;
    return dets;
}

} // namespace ma
