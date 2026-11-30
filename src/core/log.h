// SPDX-License-Identifier: BSD-2-Clause
// Logging through syslog(3), optionally mirrored to stderr (LOG_PERROR).
#pragma once

#include <sys/cdefs.h>
#include <syslog.h>

namespace ma::log {

// max_level: LOG_ERR .. LOG_DEBUG. Messages above it are dropped.
void init(const char *ident, bool to_stderr, int max_level);
void write(int level, const char *fmt, ...) __printflike(2, 3);
void shutdown();

} // namespace ma::log

#define LOGE(...) ::ma::log::write(LOG_ERR, __VA_ARGS__)
#define LOGW(...) ::ma::log::write(LOG_WARNING, __VA_ARGS__)
#define LOGI(...) ::ma::log::write(LOG_INFO, __VA_ARGS__)
#define LOGD(...) ::ma::log::write(LOG_DEBUG, __VA_ARGS__)
