// SPDX-License-Identifier: BSD-2-Clause
// "Latest wins" single-slot handoff between one producer and any number of
// readers. The producer publishes a shared_ptr; readers take the newest value
// and never wait on processing. Old values are released when the last reader
// drops them, so frames are never copied.
//
// libc++ (FreeBSD base, clang 19) does not implement
// std::atomic<std::shared_ptr>, so the pointer swap is guarded by a mutex.
// The critical section is a single refcounted pointer copy (tens of ns).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

namespace ma {

template <typename T>
class LatestSlot {
public:
    void publish(std::shared_ptr<const T> v) {
        {
            std::lock_guard lk(mu_);
            value_.swap(v);
            seq_.fetch_add(1, std::memory_order_release);
        }
        // `v` (the previous value) is released outside the lock.
    }

    std::shared_ptr<const T> take() const {
        std::lock_guard lk(mu_);
        return value_;
    }

    // Returns the value only if it is newer than `last_seen`, updating it.
    std::shared_ptr<const T> take_if_newer(uint64_t &last_seen) const {
        if (seq_.load(std::memory_order_acquire) == last_seen)
            return nullptr;
        std::lock_guard lk(mu_);
        last_seen = seq_.load(std::memory_order_relaxed);
        return value_;
    }

    uint64_t sequence() const { return seq_.load(std::memory_order_acquire); }

private:
    mutable std::mutex mu_;
    std::shared_ptr<const T> value_;
    std::atomic<uint64_t> seq_{0};
};

} // namespace ma
