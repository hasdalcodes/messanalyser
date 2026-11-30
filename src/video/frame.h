// SPDX-License-Identifier: BSD-2-Clause
// A decoded video frame shared between threads (display, analysis, web).
// Owns one reference to the AVFrame buffers; no pixel copies are made.
#pragma once

extern "C" {
#include <libavutil/frame.h>
}

#include <cstdint>

namespace ma {

struct Frame {
    AVFrame *av = nullptr;   // YUV420P, YUVJ420P or NV12
    uint64_t seq = 0;        // per-camera sequence number
    double t = 0;            // monotonic arrival time (s)

    Frame() = default;
    Frame(const Frame &) = delete;
    Frame &operator=(const Frame &) = delete;
    ~Frame() { av_frame_free(&av); }

    int width() const { return av->width; }
    int height() const { return av->height; }
};

} // namespace ma
