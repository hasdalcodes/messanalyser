// SPDX-License-Identifier: BSD-2-Clause
// Small filesystem helpers.
#pragma once

#include <sys/stat.h>

#include <cerrno>
#include <string>

namespace ma {

// mkdir -p; returns false (errno set) on failure.
inline bool mkdirs(const std::string &path, mode_t mode = 0750) {
    size_t pos = 0;
    while (pos != std::string::npos) {
        pos = path.find('/', pos + 1);
        std::string cur = path.substr(0, pos);
        if (!cur.empty() && mkdir(cur.c_str(), mode) != 0 && errno != EEXIST)
            return false;
    }
    return true;
}

} // namespace ma
