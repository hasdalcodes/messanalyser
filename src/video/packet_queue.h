// SPDX-License-Identifier: BSD-2-Clause
// Bounded packet queue between the demux thread and the decode thread.
//
// Live sources (push_live): the demuxer never blocks. If the decoder falls
// behind and the queue fills up, all queued (now stale) packets are dropped
// and further packets are discarded until the next keyframe, so the decoder
// never sees a broken reference chain and latency stays bounded.
//
// Files (push_wait): the demuxer blocks while the queue is full (backpressure;
// the decoder paces playback).
#pragma once

extern "C" {
#include <libavcodec/packet.h>
}

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>

namespace ma {

class PacketQueue {
public:
    struct Item {
        AVPacket *pkt = nullptr;  // owned by the receiver after pop()
        bool flush = false;       // decoder flush marker (file loop / discontinuity)
    };

    explicit PacketQueue(size_t capacity) : cap_(capacity) {}
    ~PacketQueue() { clear(); }
    PacketQueue(const PacketQueue &) = delete;
    PacketQueue &operator=(const PacketQueue &) = delete;

    // Takes ownership of `p` (frees it if dropped). Returns false if dropped.
    bool push_live(AVPacket *p) {
        std::lock_guard lk(mu_);
        if (closed_) {
            av_packet_free(&p);
            return false;
        }
        const bool key = p->flags & AV_PKT_FLAG_KEY;
        if (need_key_ && !key) {
            ++dropped_;
            av_packet_free(&p);
            return false;
        }
        need_key_ = false;
        if (q_.size() >= cap_) {
            dropped_ += q_.size();
            clear_locked();
            if (!key) {
                need_key_ = true;
                ++dropped_;
                av_packet_free(&p);
                return false;
            }
        }
        q_.push_back({p, false});
        cv_.notify_one();
        return true;
    }

    // Blocks while full. Takes ownership of `p` (pass nullptr with flush=true
    // for a flush marker). Returns false if the queue was closed.
    bool push_wait(AVPacket *p, bool flush = false) {
        std::unique_lock lk(mu_);
        cv_.wait(lk, [&] { return closed_ || q_.size() < cap_; });
        if (closed_) {
            av_packet_free(&p);
            return false;
        }
        q_.push_back({p, flush});
        cv_.notify_all();
        return true;
    }

    // Blocks until an item is available. Returns false once closed and empty.
    bool pop(Item &out) {
        std::unique_lock lk(mu_);
        cv_.wait(lk, [&] { return closed_ || !q_.empty(); });
        if (q_.empty())
            return false;
        out = q_.front();
        q_.pop_front();
        cv_.notify_all();
        return true;
    }

    void close() {
        std::lock_guard lk(mu_);
        closed_ = true;
        cv_.notify_all();
    }

    void clear() {
        std::lock_guard lk(mu_);
        clear_locked();
    }

    size_t dropped() const {
        std::lock_guard lk(mu_);
        return dropped_;
    }

    size_t size() const {
        std::lock_guard lk(mu_);
        return q_.size();
    }

private:
    void clear_locked() {
        for (auto &it : q_)
            av_packet_free(&it.pkt);
        q_.clear();
    }

    const size_t cap_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Item> q_;
    bool closed_ = false;
    bool need_key_ = false;
    size_t dropped_ = 0;
};

} // namespace ma
