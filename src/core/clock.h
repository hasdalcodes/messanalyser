// SPDX-License-Identifier: BSD-2-Clause
// Time helpers. Durations use CLOCK_MONOTONIC (immune to wall-clock jumps);
// log timestamps use CLOCK_REALTIME.
#pragma once

#include <ctime>
#include <cstdint>

namespace ma {

// Seconds since an arbitrary monotonic origin.
inline double mono_now() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC_FAST, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

// Unix epoch milliseconds, for persisted events.
inline int64_t wall_ms() {
    timespec ts;
    clock_gettime(CLOCK_REALTIME_FAST, &ts);
    return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

} // namespace ma
