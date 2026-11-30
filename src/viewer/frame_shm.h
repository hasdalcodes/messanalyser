// SPDX-License-Identifier: BSD-2-Clause
// Video frames from the service to messanalyser-view through shared memory.
//
// The service creates an anonymous shared-memory object per camera
// (shm_open(SHM_ANON)) and passes its descriptor over the UNIX socket
// (SCM_RIGHTS). Layout: a header, then `slots` frame slots of tightly packed
// I420 (Y, U, V). Writing uses a per-slot sequence lock: the slot's sequence
// is odd while being written and even (2 * frame number) when complete, and
// `latest` names the newest complete frame. The viewer maps it read-only,
// uploads straight from it, then re-checks the slot sequence; if the writer
// lapped it meanwhile, the frame is simply taken again next time.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

struct AVFrame;

namespace ma::view {

constexpr uint32_t kShmMagic = 0x4d41464d;  // "MAFM"
constexpr int kShmSlots = 4;

struct ShmHeader {
    uint32_t magic, version;
    uint32_t width, height;
    uint32_t slots;
    int32_t colorspace;          // SDL_Colorspace of the frames
    uint64_t slot_size;          // bytes per slot (w*h*3/2)
    uint64_t data_offset;        // from the start of the mapping
    std::atomic<uint64_t> latest;              // newest complete frame number (0 = none)
    std::atomic<uint64_t> slot_seq[kShmSlots]; // 2n = frame n complete, odd = being written
};
static_assert(std::atomic<uint64_t>::is_always_lock_free);

class ShmWriter {
public:
    ~ShmWriter();
    // (Re)creates the region for this frame geometry. Returns the descriptor
    // to send (a dup; the caller's copy is closed after sending).
    int create(int width, int height, int colorspace, std::string &err);
    bool matches(int width, int height, int colorspace) const {
        return hdr_ && int(hdr_->width) == width && int(hdr_->height) == height && hdr_->colorspace == colorspace;
    }
    // Copies a YUV420P / YUVJ420P / NV12 frame into the next slot.
    void write(const AVFrame *f);
    bool valid() const { return hdr_ != nullptr; }
    // A new descriptor for the current region (one per viewer), or -1.
    int dup_fd() const;

private:
    void unmap();
    int fd_ = -1;
    size_t size_ = 0;
    ShmHeader *hdr_ = nullptr;
    uint64_t next_ = 1;
};

struct ShmFrame {
    int width = 0, height = 0, colorspace = 0;
    const uint8_t *y = nullptr, *u = nullptr, *v = nullptr;
    uint64_t seq = 0;   // frame number
    unsigned slot = 0;
};

class ShmReader {
public:
    ~ShmReader();
    bool map(int fd, std::string &err);  // takes ownership of fd
    bool mapped() const { return hdr_ != nullptr; }
    // Newest complete frame if newer than `last`.
    bool latest(uint64_t &last, ShmFrame &out) const;
    // After using the planes: were they overwritten meanwhile?
    bool still_valid(const ShmFrame &f) const;

private:
    void unmap();
    size_t size_ = 0;
    const ShmHeader *hdr_ = nullptr;
};

} // namespace ma::view
