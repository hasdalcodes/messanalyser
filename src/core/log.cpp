// SPDX-License-Identifier: BSD-2-Clause
#include "log.h"

#include <atomic>
#include <cstdarg>

namespace ma::log {

namespace {
std::atomic<int> g_max_level{LOG_INFO};
}

void init(const char *ident, bool to_stderr, int max_level) {
    g_max_level = max_level;
    openlog(ident, LOG_PID | LOG_NDELAY | (to_stderr ? LOG_PERROR : 0), LOG_DAEMON);
    setlogmask(LOG_UPTO(max_level));
}

void write(int level, const char *fmt, ...) {
    if (level > g_max_level.load(std::memory_order_relaxed))
        return;
    va_list ap;
    va_start(ap, fmt);
    vsyslog(level, fmt, ap);
    va_end(ap);
}

void shutdown() { closelog(); }

} // namespace ma::log
