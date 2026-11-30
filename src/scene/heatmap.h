// SPDX-License-Identifier: BSD-2-Clause
// Per-camera presence heatmaps: person-seconds spent at each spot of the
// floor (track anchor points), for guests and staff separately, over today
// and over a sliding last hour (12 five-minute bins). Today's grids are saved
// to <data_dir>/heatmaps/<camera>/<YYYY-MM-DD>.bin so they survive restarts
// and past days stay viewable.
#pragma once

#include "../core/geometry.h"

#include <opencv2/core.hpp>

#include <array>
#include <cstdint>
#include <mutex>
#include <string>

namespace ma {

enum class HeatGroup { Guests, Staff, All };
enum class HeatWindow { Hour, Today };

const char *to_string(HeatGroup g);
const char *to_string(HeatWindow w);
bool parse_heat(const std::string &group, const std::string &window, HeatGroup &g, HeatWindow &w);

class Heatmap {
public:
    static constexpr int kW = 160, kH = 90;

    Heatmap(std::string camera, std::string dir);

    // Adds `seconds` of presence at a normalised point (analysis thread).
    void add(Point p, bool staff, double seconds);
    // Copy of a grid (CV_32F kH x kW, person-seconds per cell).
    cv::Mat grid(HeatGroup g, HeatWindow w) const;
    // Colour image (RGBA, CV_8UC4) of size w x h: one warm hue, opacity
    // rising with presence (normalised to the 99th percentile).
    static cv::Mat render(const cv::Mat &grid, int w, int h);

    bool load();                  // today's file, if any
    bool save(std::string &err);  // today's grids
    // Saved grid of a past day (or today from memory). Empty if none.
    cv::Mat day_grid(const std::string &day, HeatGroup g) const;
    std::string today() const;

private:
    void roll(int64_t now_s);  // advance day / 5-minute bins (mu_ held)
    bool save_locked(std::string &err);
    std::string path_for(const std::string &day) const;

    std::string camera_, dir_;
    mutable std::mutex mu_;
    std::string day_;
    std::array<cv::Mat, 2> today_;                   // [guests, staff]
    std::array<std::array<cv::Mat, 2>, 12> bins_;    // 5-minute bins of the last hour
    int64_t slot_ = -1;                              // current 5-minute slot number
    cv::Mat kernel_;
};

} // namespace ma
