// SPDX-License-Identifier: BSD-2-Clause
// Remuxes a camera's H.264 packets (no re-encoding) into fragmented MP4 for
// browsers (Media Source Extensions). One fragment per frame keeps latency
// low. Fragments since the last keyframe are kept, so a viewer that connects
// mid-stream gets: init segment + that GOP, and can start decoding at once.
//
// Runs on the camera's demux thread (via VideoSource's packet observer) and
// only does work while at least one viewer is attached.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/codec_par.h>
#include <libavutil/rational.h>
}

struct AVFormatContext;
struct AVIOContext;
struct AVPacket;

namespace ma {

// Receives the demuxed video stream (called on the demux thread).
class PacketObserver {
public:
    virtual ~PacketObserver() = default;
    virtual void on_stream(const AVCodecParameters *par, AVRational time_base) = 0;
    virtual void on_packet(const AVPacket *pkt) = 0;
    virtual void on_discontinuity() = 0;  // file loop / reconnect: timestamps restart
};

struct Fmp4Fragment {
    uint64_t seq = 0;
    bool keyframe = false;
    std::vector<uint8_t> data;
};

class Fmp4Muxer final : public PacketObserver {
public:
    Fmp4Muxer();
    ~Fmp4Muxer() override;

    // Viewer bookkeeping (web thread). Muxing runs only while viewers > 0.
    void add_viewer();
    void remove_viewer();

    // Stream facts for the browser.
    bool supported() const { return supported_.load(); }  // H.264 only
    std::string codec_string() const;                     // e.g. "avc1.42c01f"
    uint64_t generation() const { return generation_.load(); }  // bumps when the init segment changes

    // Sequence number of the newest fragment (cheap "anything new?" check).
    uint64_t latest_seq() const {
        std::lock_guard lk(mu_);
        return seq_;
    }
    // Init segment (empty until the muxer has started).
    std::shared_ptr<const std::vector<uint8_t>> init_segment() const;
    // Fragments with seq > after. With after == 0 (a new viewer): from the
    // last keyframe on. Returns the new high-water mark in `last`.
    std::vector<std::shared_ptr<const Fmp4Fragment>> fragments_after(uint64_t after, uint64_t &last) const;

    // PacketObserver
    void on_stream(const AVCodecParameters *par, AVRational time_base) override;
    void on_packet(const AVPacket *pkt) override;
    void on_discontinuity() override;

private:
    bool start_muxer();
    void stop_muxer();
    static int write_cb(void *opaque, const uint8_t *buf, int size);

    // Demux-thread state.
    AVCodecParameters *par_ = nullptr;
    AVRational in_tb_{1, 90000};
    AVFormatContext *oc_ = nullptr;
    AVIOContext *pb_ = nullptr;
    std::vector<uint8_t> out_;     // bytes written by the muxer since the last flush
    int64_t ts_offset_ = 0, last_dts_ = INT64_MIN, last_dur_ = 0;
    std::atomic<bool> need_restart_{false};  // set by add_viewer() on the web thread

    std::atomic<int> viewers_{0};
    std::atomic<bool> supported_{false};
    std::atomic<uint64_t> generation_{0};

    mutable std::mutex mu_;  // guards everything below
    std::string codec_;
    std::shared_ptr<const std::vector<uint8_t>> init_;
    std::deque<std::shared_ptr<const Fmp4Fragment>> frags_;  // from the last keyframe on
    uint64_t seq_ = 0;
};

} // namespace ma
