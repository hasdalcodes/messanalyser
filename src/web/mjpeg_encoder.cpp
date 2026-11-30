// SPDX-License-Identifier: BSD-2-Clause
#include "mjpeg_encoder.h"

#include "../core/clock.h"
#include "../scene/overlay_text.h"

extern "C" {
#include <libswscale/swscale.h>
}

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <pthread_np.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>

namespace ma {

namespace {

cv::Scalar bgr(Rgb c) { return {double(c.b), double(c.g), double(c.r)}; }

void label(cv::Mat &img, const std::string &text, cv::Point at, cv::Scalar bg, double scale) {
    int base = 0;
    cv::Size ts = cv::getTextSize(text, cv::FONT_HERSHEY_SIMPLEX, scale, 1, &base);
    at.x = std::clamp(at.x, 2, std::max(2, img.cols - ts.width - 6));
    at.y = std::max(at.y, ts.height + 6);
    cv::rectangle(img, {at.x - 3, at.y - ts.height - 4}, {at.x + ts.width + 3, at.y + base},
                  bg, cv::FILLED);
    cv::putText(img, text, at, cv::FONT_HERSHEY_SIMPLEX, scale, {255, 255, 255}, 1, cv::LINE_AA);
}

} // namespace

MjpegEncoder::MjpegEncoder(const CameraConfig &cfg, const VideoSource &src,
                           const SceneEngine &engine)
    : cfg_(cfg), src_(src), engine_(engine) {}

MjpegEncoder::~MjpegEncoder() {
    stop();
    sws_freeContext(sws_);
}

void MjpegEncoder::start() {
    thread_ = std::thread([this] {
        std::string name = "ma-mjpeg-" + cfg_.id;
        pthread_set_name_np(pthread_self(), name.substr(0, 19).c_str());
        run();
    });
}

void MjpegEncoder::stop() {
    stop_ = true;
    if (thread_.joinable())
        thread_.join();
}

void MjpegEncoder::run() {
    const double period = 1.0 / cfg_.mjpeg.fps;
    uint64_t seq = 0;
    double next = mono_now();
    while (!stop_) {
        if (viewers_.load() == 0) {
            usleep(100000);
            next = mono_now();
            continue;
        }
        double now = mono_now();
        if (now < next) {
            usleep(useconds_t(std::min(next - now, 0.05) * 1e6));
            continue;
        }
        next = std::max(next + period, now);
        auto frame = src_.frames().take_if_newer(seq);
        if (!frame)
            continue;
        auto scene = engine_.scene().take();
        encode(*frame, scene.get());
    }
}

void MjpegEncoder::encode(const Frame &frame, const SceneState *scene) {
    const AVFrame *f = frame.av;
    const int w = std::min(cfg_.mjpeg.width, f->width) & ~1;
    const int h = std::max(2, int(std::lround(double(f->height) * w / f->width)) & ~1);
    sws_ = sws_getCachedContext(sws_, f->width, f->height, AVPixelFormat(f->format), w, h,
                                AV_PIX_FMT_BGR24, SWS_BILINEAR, nullptr, nullptr, nullptr);
    cv::Mat img(h, w, CV_8UC3);
    uint8_t *dst[1] = {img.data};
    int stride[1] = {int(img.step)};
    sws_scale(sws_, f->data, f->linesize, 0, f->height, dst, stride);

    if (scene) {
        const double scale = std::max(0.4, w / 1600.0);
        auto pt = [&](Point p) { return cv::Point(int(p.x * w), int(p.y * h)); };
        auto poly = [&](const Polygon &pg) {
            std::vector<cv::Point> v;
            for (auto &p : pg)
                v.push_back(pt(p));
            return v;
        };
        for (auto &pg : scene->ignore)
            cv::polylines(img, poly(pg), true, {160, 160, 160}, 1, cv::LINE_AA);
        for (auto &pg : scene->staff_zones)
            cv::polylines(img, poly(pg), true, {220, 90, 255}, 1, cv::LINE_AA);
        for (auto &t : scene->tables) {
            cv::Scalar c = bgr(state_color(t.state));
            cv::polylines(img, poly(t.poly), true, c, 2, cv::LINE_AA);
            if (t.alerts_unacked && int(frame.t * 2) % 2 == 0)  // unacknowledged alert: flashing red
                cv::polylines(img, poly(t.poly), true, {40, 40, 255}, 5, cv::LINE_AA);
            Rect bb = polygon_bounds(t.poly);
            label(img, table_label(t, " - "), pt({bb.x, bb.y}) - cv::Point(0, 4), c * 0.55, scale);
        }
        for (auto &tk : scene->tracks) {
            if (!tk.confirmed)
                continue;
            cv::Scalar c = tk.staff ? cv::Scalar(220, 90, 255) : cv::Scalar(255, 170, 80);
            cv::rectangle(img, cv::Rect(pt({tk.box.x, tk.box.y}), pt({tk.box.x + tk.box.w, tk.box.y + tk.box.h})),
                          c, 1, cv::LINE_AA);
        }
    }

    auto jpg = std::make_shared<Jpeg>();
    cv::imencode(".jpg", img, *jpg, {cv::IMWRITE_JPEG_QUALITY, cfg_.mjpeg.quality});
    out_.publish(std::move(jpg));
}

} // namespace ma
