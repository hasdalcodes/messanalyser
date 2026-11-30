// SPDX-License-Identifier: BSD-2-Clause
// Table status colours and label text, shared by the SDL overlay and the
// server-side MJPEG overlay so both always look the same.
#pragma once

#include "scene_state.h"

#include <cstdint>
#include <string>

namespace ma {

struct Rgb {
    uint8_t r, g, b;
};

Rgb state_color(TableState s);
std::string hms(double seconds);        // 01:02:03
std::string short_dur(double seconds);  // 45s, 12m, 1h05m
// "T4 · 3 ppl · 00:42:10 · staff 6m". `sep` lets ASCII-only renderers
// (OpenCV's Hershey fonts) use " - " instead of " · ".
// Guest count (raw: the live in-zone count) with "+" when capped at seats and
// " (3?)" while a lower count waits out count_drop_s.
std::string count_text(const TableView &t, bool raw = false);
std::string table_label(const TableView &t, const char *sep = " · ");

} // namespace ma
