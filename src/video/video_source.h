// SPDX-License-Identifier: BSD-2-Clause
// One camera input. Two threads per camera:
//   ma-vid-<id>  demux (RTSP or file): reads packets, detects stalls,
//                reconnects with exponential backoff
//   ma-dec-<id>  decode: packets -> frames, file pacing, publishes the
//                newest frame into a LatestSlot
// They are connected by a bounded PacketQueue.
#pragma once

#include "../core/config.h"
#include "../core/spsc_slot.h"
#include "frame.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

struct AVCodecContext;
struct AVFrame;
struct SwsContext;

namespace ma {

class PacketQueue;
class PacketObserver;

struct StreamInfo {
    std::string codec;  // e.g. "h264", "hevc"
    int width = 0, height = 0;
};

class VideoSource {
public:
    explicit VideoSource(const CameraConfig &cfg);
    ~VideoSource();

    void start();
    void stop();

    const LatestSlot<Frame> &frames() const { return frames_; }
    bool connected() const { return connected_.load(); }
    double decode_fps() const { return fps_.load(); }
    uint64_t dropped_packets() const { return dropped_.load(); }
    std::string status() const;
    const std::string &camera_id() const { return cfg_.id; }
    StreamInfo stream_info() const;
    // Receives every demuxed video packet on the demux thread (e.g. the fMP4
    // muxer for the web). Set before start().
    void set_packet_observer(PacketObserver *o) { observer_ = o; }

private:
    void run();      // demux thread
    bool session();  // one connect..disconnect cycle; false = do not retry
    void decode_loop(AVCodecContext *dec, PacketQueue &q, double time_base, bool network);
    void emit(AVFrame *f, double time_base, bool network);
    void set_status(const std::string &s);

    CameraConfig cfg_;
    LatestSlot<Frame> frames_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> connected_{false};
    std::atomic<double> fps_{0};
    std::atomic<double> last_io_{0};  // monotonic time of last successful read
    std::atomic<uint64_t> dropped_{0};
    mutable std::mutex status_mu_;
    std::string status_ = "starting";
    StreamInfo info_;  // guarded by status_mu_
    PacketObserver *observer_ = nullptr;
    std::thread thread_;

    // Decode-thread state (only touched by the decode thread).
    uint64_t seq_ = 0;
    double pace_base_t_ = -1, pace_base_pts_ = 0;
    double fps_t0_ = 0;
    int fps_n_ = 0;
    SwsContext *sws_ = nullptr;

    friend int video_interrupt_cb(void *);
};

} // namespace ma
