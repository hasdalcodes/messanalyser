// SPDX-License-Identifier: BSD-2-Clause
// Server-side annotated MJPEG for one camera: latest frame -> scale ->
// overlay (same look as the SDL window) -> JPEG. Its thread only encodes
// while at least one viewer is attached; the web server streams the latest
// JPEG to each viewer.
#pragma once

#include "../core/config.h"
#include "../core/spsc_slot.h"
#include "../scene/scene_engine.h"
#include "../video/video_source.h"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

struct SwsContext;

namespace ma {

using Jpeg = std::vector<uint8_t>;

class MjpegEncoder {
public:
    MjpegEncoder(const CameraConfig &cfg, const VideoSource &src, const SceneEngine &engine);
    ~MjpegEncoder();

    void start();
    void stop();
    void add_viewer() { ++viewers_; }
    void remove_viewer() {
        if (viewers_.load() > 0)
            --viewers_;
    }
    const LatestSlot<Jpeg> &jpeg() const { return out_; }

private:
    void run();
    void encode(const Frame &f, const SceneState *scene);

    CameraConfig cfg_;
    const VideoSource &src_;
    const SceneEngine &engine_;
    LatestSlot<Jpeg> out_;
    std::atomic<int> viewers_{0};
    std::atomic<bool> stop_{false};
    std::thread thread_;
    SwsContext *sws_ = nullptr;
};

} // namespace ma
