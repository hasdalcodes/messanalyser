// SPDX-License-Identifier: BSD-2-Clause
#include "overlay_text.h"

#include <algorithm>
#include <cstdio>

namespace ma {

Rgb state_color(TableState s) {
    switch (s) {
    case TableState::Free: return {60, 200, 90};
    case TableState::Arriving: return {150, 230, 240};
    case TableState::Occupied: return {235, 60, 60};
    case TableState::Vacating: return {255, 150, 40};
    case TableState::NeedsCleaning: return {255, 205, 0};
    }
    return {200, 200, 200};
}

std::string hms(double s) {
    int t = std::max(0, int(s));
    char b[16];
    snprintf(b, sizeof b, "%02d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
    return b;
}

std::string short_dur(double s) {
    int t = std::max(0, int(s));
    char b[16];
    if (t < 60)
        snprintf(b, sizeof b, "%ds", t);
    else if (t < 3600)
        snprintf(b, sizeof b, "%dm", t / 60);
    else
        snprintf(b, sizeof b, "%dh%02dm", t / 3600, t / 60 % 60);
    return b;
}

// Head count; "+" marks a count clamped to the table's seats.
std::string count_text(const TableView &t, bool raw) {
    int n = raw ? t.raw_count : t.count;
    bool over = raw ? (t.seats > 0 && n > t.seats) : t.over_seats;
    if (t.seats > 0 && n > t.seats)
        n = t.seats;
    std::string s = std::to_string(n) + (over ? "+" : "");
    if (!raw && t.dropping > 0)
        s += " (" + std::to_string(t.dropping) + "?)";  // may drop to this
    return s;
}

std::string table_label(const TableView &t, const char *sep) {
    const std::string s = sep;
    switch (t.state) {
    case TableState::Free:
        return t.name + s + "free";
    case TableState::Arriving:
        return t.name + s + "arriving (" + count_text(t, true) + ")";
    case TableState::NeedsCleaning:
        return t.name + s + "needs cleaning";
    case TableState::Occupied:
    case TableState::Vacating: {
        std::string l = t.name + s + count_text(t, false) + " ppl" + s + hms(t.dwell);
        if (t.since_staff)
            l += s + "staff " + short_dur(*t.since_staff);
        if (t.state == TableState::Vacating)
            l += s + "away";
        return l;
    }
    }
    return t.name;
}

} // namespace ma
