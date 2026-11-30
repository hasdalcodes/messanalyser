// SPDX-License-Identifier: BSD-2-Clause
#include "heatmap.h"

#include "../core/fsutil.h"

#include <opencv2/imgproc.hpp>

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace ma {

namespace {

constexpr uint32_t kMagic = 0x4d414854;  // "MAHT"
constexpr int kSlotS = 300;

std::string local_day(time_t t) {
    struct tm tm;
    char b[16];
    strftime(b, sizeof b, "%Y-%m-%d", localtime_r(&t, &tm));
    return b;
}

} // namespace

const char *to_string(HeatGroup g) {
    return g == HeatGroup::Guests ? "guests" : g == HeatGroup::Staff ? "staff" : "all";
}
const char *to_string(HeatWindow w) { return w == HeatWindow::Hour ? "hour" : "today"; }

bool parse_heat(const std::string &group, const std::string &window, HeatGroup &g, HeatWindow &w) {
    if (group == "guests") g = HeatGroup::Guests;
    else if (group == "staff") g = HeatGroup::Staff;
    else if (group == "all" || group.empty()) g = HeatGroup::All;
    else return false;
    if (window == "hour") w = HeatWindow::Hour;
    else if (window == "today" || window.empty()) w = HeatWindow::Today;
    else return false;
    return true;
}

Heatmap::Heatmap(std::string camera, std::string dir)
    : camera_(std::move(camera)), dir_(std::move(dir)) {
    for (auto &m : today_)
        m = cv::Mat::zeros(kH, kW, CV_32F);
    for (auto &b : bins_)
        for (auto &m : b)
            m = cv::Mat::zeros(kH, kW, CV_32F);
    // Small Gaussian splat so a person covers a few cells.
    cv::Mat k1 = cv::getGaussianKernel(5, 1.0, CV_32F);
    kernel_ = k1 * k1.t();
    day_ = local_day(time(nullptr));
}

std::string Heatmap::today() const {
    std::lock_guard lk(mu_);
    return day_;
}

std::string Heatmap::path_for(const std::string &day) const {
    return dir_ + "/" + camera_ + "/" + day + ".bin";
}

void Heatmap::roll(int64_t now_s) {
    std::string d = local_day(time_t(now_s));
    if (d != day_) {
        // New day: persist the finished one, start fresh.
        std::string err;
        save_locked(err);
        day_ = d;
        for (auto &m : today_)
            m.setTo(0);
    }
    int64_t slot = now_s / kSlotS;
    if (slot_ < 0) {
        slot_ = slot;
        return;
    }
    // Clear the bins we skipped over (at most a full hour's worth).
    for (int64_t s = slot_ + 1; s <= slot && s <= slot_ + 12; ++s)
        for (auto &m : bins_[size_t(s % 12)])
            m.setTo(0);
    slot_ = std::max(slot_, slot);
}

void Heatmap::add(Point p, bool staff, double seconds) {
    if (!(p.x >= 0 && p.x <= 1 && p.y >= 0 && p.y <= 1) || seconds <= 0)
        return;
    std::lock_guard lk(mu_);
    roll(int64_t(time(nullptr)));
    const int cx = std::clamp(int(p.x * kW), 0, kW - 1), cy = std::clamp(int(p.y * kH), 0, kH - 1);
    const int g = staff ? 1 : 0;
    cv::Mat &bin = bins_[size_t(slot_ % 12)][size_t(g)];
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx) {
            int x = cx + dx, y = cy + dy;
            if (x < 0 || y < 0 || x >= kW || y >= kH)
                continue;
            float v = float(seconds) * kernel_.at<float>(dy + 2, dx + 2);
            today_[size_t(g)].at<float>(y, x) += v;
            bin.at<float>(y, x) += v;
        }
}

cv::Mat Heatmap::grid(HeatGroup g, HeatWindow w) const {
    std::lock_guard lk(mu_);
    const_cast<Heatmap *>(this)->roll(int64_t(time(nullptr)));
    auto pick = [&](int i) {
        if (w == HeatWindow::Today)
            return today_[size_t(i)].clone();
        cv::Mat s = cv::Mat::zeros(kH, kW, CV_32F);
        for (auto &b : bins_)
            s += b[size_t(i)];
        return s;
    };
    if (g == HeatGroup::Guests)
        return pick(0);
    if (g == HeatGroup::Staff)
        return pick(1);
    cv::Mat a = pick(0);
    a += pick(1);
    return a;
}

cv::Mat Heatmap::render(const cv::Mat &grid, int w, int h) {
    cv::Mat g;
    cv::GaussianBlur(grid, g, {5, 5}, 0);
    // 99th percentile as the top of the scale (robust to one hot spot).
    std::vector<float> vals;
    vals.reserve(size_t(g.total()));
    for (int y = 0; y < g.rows; ++y) {
        const float *r = g.ptr<float>(y);
        for (int x = 0; x < g.cols; ++x)
            if (r[x] > 0)
                vals.push_back(r[x]);
    }
    float top = 1;
    if (!vals.empty()) {
        size_t k = std::min(vals.size() - 1, size_t(vals.size() * 0.99));
        std::nth_element(vals.begin(), vals.begin() + long(k), vals.end());
        top = std::max(vals[k], 1e-3f);
    }
    cv::Mat up;
    cv::resize(g, up, {w, h}, 0, 0, cv::INTER_CUBIC);
    cv::Mat out(h, w, CV_8UC4);
    // Single warm hue; opacity carries the magnitude, with a slight darkening
    // at the top end so dense areas read stronger.
    for (int y = 0; y < h; ++y) {
        const float *s = up.ptr<float>(y);
        uint8_t *d = out.ptr<uint8_t>(y);
        for (int x = 0; x < w; ++x, d += 4) {
            float v = std::clamp(s[x] / top, 0.f, 1.f);
            v = std::pow(v, 0.6f);
            d[0] = uint8_t(255 - 40 * v);   // R
            d[1] = uint8_t(150 - 110 * v);  // G
            d[2] = uint8_t(40 - 20 * v);    // B
            d[3] = uint8_t(v < 0.03f ? 0 : 40 + 180 * v);  // A
        }
    }
    return out;
}

bool Heatmap::save(std::string &err) {
    std::lock_guard lk(mu_);
    return save_locked(err);
}

bool Heatmap::save_locked(std::string &err) {
    if (!mkdirs(dir_ + "/" + camera_))
        return err = dir_ + ": " + strerror(errno), false;
    std::string path = path_for(day_), tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f)
        return err = tmp + ": " + strerror(errno), false;
    uint32_t hdr[3] = {kMagic, uint32_t(kW), uint32_t(kH)};
    bool ok = fwrite(hdr, sizeof hdr, 1, f) == 1;
    for (auto &m : today_)
        ok = ok && fwrite(m.data, sizeof(float), size_t(kW * kH), f) == size_t(kW * kH);
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return err = path + ": write failed", false;
    }
    return true;
}

static bool read_grids(const std::string &path, cv::Mat &guests, cv::Mat &staff) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    uint32_t hdr[3];
    bool ok = fread(hdr, sizeof hdr, 1, f) == 1 && hdr[0] == kMagic && hdr[1] == uint32_t(Heatmap::kW) &&
              hdr[2] == uint32_t(Heatmap::kH);
    guests = cv::Mat::zeros(Heatmap::kH, Heatmap::kW, CV_32F);
    staff = cv::Mat::zeros(Heatmap::kH, Heatmap::kW, CV_32F);
    const size_t n = size_t(Heatmap::kW * Heatmap::kH);
    ok = ok && fread(guests.data, sizeof(float), n, f) == n && fread(staff.data, sizeof(float), n, f) == n;
    fclose(f);
    return ok;
}

bool Heatmap::load() {
    std::lock_guard lk(mu_);
    cv::Mat g, s;
    if (!read_grids(path_for(day_), g, s))
        return false;
    today_[0] = g;
    today_[1] = s;
    return true;
}

cv::Mat Heatmap::day_grid(const std::string &day, HeatGroup grp) const {
    if (day.empty() || day == today())
        return grid(grp, HeatWindow::Today);
    if (day.size() != 10 || day.find('/') != std::string::npos || day.find('.') != std::string::npos)
        return {};
    cv::Mat g, s;
    if (!read_grids(path_for(day), g, s))
        return {};
    if (grp == HeatGroup::Guests)
        return g;
    if (grp == HeatGroup::Staff)
        return s;
    return g + s;
}

} // namespace ma
