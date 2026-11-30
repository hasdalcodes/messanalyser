// SPDX-License-Identifier: BSD-2-Clause
#include "frame_shm.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <new>

namespace ma::view {

namespace {
constexpr size_t kHeaderBytes = 4096;  // page-aligned frame data
}

// ---- writer (service) -----------------------------------------------------------

ShmWriter::~ShmWriter() { unmap(); }

void ShmWriter::unmap() {
    if (hdr_)
        munmap(hdr_, size_);
    if (fd_ >= 0)
        close(fd_);
    hdr_ = nullptr;
    fd_ = -1;
}

int ShmWriter::create(int w, int h, int colorspace, std::string &err) {
    unmap();
    const uint64_t slot = uint64_t(w) * h * 3 / 2;
    size_ = kHeaderBytes + slot * kShmSlots;
    fd_ = shm_open(SHM_ANON, O_RDWR | O_CLOEXEC, 0600);
    if (fd_ < 0 || ftruncate(fd_, off_t(size_)) != 0) {
        err = std::string("shared memory: ") + strerror(errno);
        unmap();
        return -1;
    }
    void *p = mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (p == MAP_FAILED) {
        err = std::string("mmap: ") + strerror(errno);
        unmap();
        return -1;
    }
    hdr_ = new (p) ShmHeader{};
    hdr_->magic = kShmMagic;
    hdr_->version = 1;
    hdr_->width = uint32_t(w);
    hdr_->height = uint32_t(h);
    hdr_->slots = kShmSlots;
    hdr_->colorspace = colorspace;
    hdr_->slot_size = slot;
    hdr_->data_offset = kHeaderBytes;
    hdr_->latest.store(0);
    for (auto &s : hdr_->slot_seq)
        s.store(0);
    next_ = 1;
    int dup_fd = fcntl(fd_, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0)
        err = std::string("dup: ") + strerror(errno);
    return dup_fd;
}

void ShmWriter::write(const AVFrame *f) {
    if (!hdr_ || f->width != int(hdr_->width) || f->height != int(hdr_->height))
        return;
    const uint64_t n = next_++;
    const unsigned slot = unsigned(n % kShmSlots);
    uint8_t *base = reinterpret_cast<uint8_t *>(hdr_) + hdr_->data_offset + slot * hdr_->slot_size;
    const int w = f->width, h = f->height, cw = w / 2, ch = h / 2;
    uint8_t *y = base, *u = base + size_t(w) * h, *v = u + size_t(cw) * ch;

    hdr_->slot_seq[slot].store(2 * n + 1, std::memory_order_release);  // writing
    std::atomic_thread_fence(std::memory_order_release);
    for (int r = 0; r < h; ++r)
        memcpy(y + size_t(r) * w, f->data[0] + size_t(r) * f->linesize[0], size_t(w));
    if (f->format == AV_PIX_FMT_NV12) {
        for (int r = 0; r < ch; ++r) {
            const uint8_t *s = f->data[1] + size_t(r) * f->linesize[1];
            uint8_t *du = u + size_t(r) * cw, *dv = v + size_t(r) * cw;
            for (int x = 0; x < cw; ++x) {
                du[x] = s[2 * x];
                dv[x] = s[2 * x + 1];
            }
        }
    } else {
        for (int r = 0; r < ch; ++r) {
            memcpy(u + size_t(r) * cw, f->data[1] + size_t(r) * f->linesize[1], size_t(cw));
            memcpy(v + size_t(r) * cw, f->data[2] + size_t(r) * f->linesize[2], size_t(cw));
        }
    }
    hdr_->slot_seq[slot].store(2 * n, std::memory_order_release);  // complete
    hdr_->latest.store(n, std::memory_order_release);
}

int ShmWriter::dup_fd() const { return fd_ >= 0 ? fcntl(fd_, F_DUPFD_CLOEXEC, 0) : -1; }

// ---- reader (viewer) ------------------------------------------------------------

ShmReader::~ShmReader() { unmap(); }

void ShmReader::unmap() {
    if (hdr_)
        munmap(const_cast<ShmHeader *>(hdr_), size_);
    hdr_ = nullptr;
}

bool ShmReader::map(int fd, std::string &err) {
    unmap();
    struct stat sb;
    if (fstat(fd, &sb) != 0 || size_t(sb.st_size) < kHeaderBytes) {
        err = "shared memory: bad object";
        close(fd);
        return false;
    }
    size_ = size_t(sb.st_size);
    void *p = mmap(nullptr, size_, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);  // the mapping stays valid
    if (p == MAP_FAILED) {
        err = std::string("mmap: ") + strerror(errno);
        return false;
    }
    hdr_ = static_cast<const ShmHeader *>(p);
    if (hdr_->magic != kShmMagic || hdr_->slots != kShmSlots ||
        hdr_->data_offset + hdr_->slot_size * hdr_->slots > size_) {
        err = "shared memory: unexpected layout";
        unmap();
        return false;
    }
    return true;
}

bool ShmReader::latest(uint64_t &last, ShmFrame &out) const {
    if (!hdr_)
        return false;
    const uint64_t n = hdr_->latest.load(std::memory_order_acquire);
    if (n == 0 || n == last)
        return false;
    const unsigned slot = unsigned(n % kShmSlots);
    if (hdr_->slot_seq[slot].load(std::memory_order_acquire) != 2 * n)
        return false;  // already being overwritten; try again next frame
    const uint8_t *base = reinterpret_cast<const uint8_t *>(hdr_) + hdr_->data_offset + slot * hdr_->slot_size;
    out.width = int(hdr_->width);
    out.height = int(hdr_->height);
    out.colorspace = hdr_->colorspace;
    out.y = base;
    out.u = base + size_t(out.width) * out.height;
    out.v = out.u + size_t(out.width / 2) * (out.height / 2);
    out.seq = n;
    out.slot = slot;
    last = n;
    return true;
}

bool ShmReader::still_valid(const ShmFrame &f) const {
    std::atomic_thread_fence(std::memory_order_acquire);
    return hdr_ && hdr_->slot_seq[f.slot].load(std::memory_order_acquire) == 2 * f.seq;
}

} // namespace ma::view
