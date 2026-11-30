// SPDX-License-Identifier: BSD-2-Clause
#include "table_suggest.h"

#include "../core/clock.h"
#include "../core/fsutil.h"
#include "../core/log.h"

#include <opencv2/imgproc.hpp>

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ma {

namespace {

constexpr uint32_t kMagic = 0x4d415354;      // "MAST"
constexpr double kSitAfterS = 60;            // presence averaging time constant (s)
constexpr double kSatPresence = 0.35;        // presence share that counts as sitting
constexpr double kHalfLifeS = 30 * 86400.0;  // forget old seating patterns

Rect bounds(const Polygon &p) { return polygon_bounds(p); }

bool overlaps(const Polygon &a, const Polygon &b) {
    Rect ra = bounds(a), rb = bounds(b);
    if (iou(ra, rb) > 0.25f)
        return true;
    // Centre of one inside the other.
    return point_in_polygon(b, ra.center()) || point_in_polygon(a, rb.center());
}

Polygon hull_polygon(const std::vector<cv::Point2f> &pts, float sx, float sy, float grow) {
    std::vector<cv::Point2f> hull;
    cv::convexHull(pts, hull);
    // Grow around the centroid so the zone covers chairs, not just foot points.
    cv::Point2f c(0, 0);
    for (auto &p : hull)
        c += p;
    c *= 1.f / float(hull.size());
    Polygon out;
    for (auto &p : hull) {
        cv::Point2f d = p - c;
        float len = std::hypot(d.x, d.y);
        cv::Point2f q = len > 1e-3f ? p + d * (grow / len) : p;
        out.push_back({std::clamp(q.x * sx, 0.f, 1.f), std::clamp(q.y * sy, 0.f, 1.f)});
    }
    return out;
}

} // namespace

SitLearner::SitLearner(std::string camera, std::string dir)
    : camera_(std::move(camera)), dir_(std::move(dir)), grid_(cv::Mat::zeros(kH, kW, CV_32F)) {}

void SitLearner::observe(const std::vector<SitObservation> &obs, double t) {
    // Track IDs are not stable enough on real footage (occlusion, CNN
    // refreshes), so sitting is decided per grid cell instead of per track:
    // each cell keeps a ~1-minute moving average of guest presence; a cell
    // that is occupied a good part of the time (>= 35 %) is being sat in.
    std::lock_guard lk(mu_);
    if (presence_.empty())
        presence_ = cv::Mat::zeros(kH, kW, CV_32F);
    const double dt = last_t_ < 0 ? 0 : std::clamp(t - last_t_, 0.0, 1.0);
    last_t_ = t;
    if (dt <= 0)
        return;
    cv::Mat now = cv::Mat::zeros(kH, kW, CV_32F);
    for (const auto &o : obs) {
        int cx = std::clamp(int(o.anchor.x * kW), 0, kW - 1), cy = std::clamp(int(o.anchor.y * kH), 0, kH - 1);
        // Box jitter moves the anchor by a few cells; mark a small area.
        cv::rectangle(now, cv::Rect(cx - 2, cy - 2, 5, 5), cv::Scalar(1), cv::FILLED);
    }
    const float a = float(dt / kSitAfterS);
    presence_ = presence_ * (1 - a) + now * a;
    cv::Mat sat;
    // Real detections drop out and anchors jump, so seated guests plateau
    // around 50 % presence; walkers stay near 3 %. 35 % separates them.
    cv::compare(presence_, kSatPresence, sat, cv::CMP_GE);
    cv::add(grid_, cv::Scalar(dt), grid_, sat);
}

cv::Mat SitLearner::grid() const {
    std::lock_guard lk(mu_);
    return grid_.clone();
}

bool SitLearner::save(std::string &err) {
    std::lock_guard lk(mu_);
    const double now = wall_ms() / 1000.0;
    if (last_decay_ > 0)
        grid_ *= std::pow(0.5, (now - last_decay_) / kHalfLifeS);
    last_decay_ = now;
    if (!mkdirs(dir_))
        return err = dir_ + ": " + strerror(errno), false;
    std::string path = dir_ + "/" + camera_ + ".bin", tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f)
        return err = tmp + ": " + strerror(errno), false;
    uint32_t hdr[3] = {kMagic, uint32_t(kW), uint32_t(kH)};
    double ts = now;
    bool ok = fwrite(hdr, sizeof hdr, 1, f) == 1 && fwrite(&ts, sizeof ts, 1, f) == 1 &&
              fwrite(grid_.data, sizeof(float), size_t(kW * kH), f) == size_t(kW * kH);
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return err = path + ": write failed", false;
    }
    return true;
}

bool SitLearner::load() {
    std::lock_guard lk(mu_);
    FILE *f = fopen((dir_ + "/" + camera_ + ".bin").c_str(), "rb");
    if (!f)
        return false;
    uint32_t hdr[3];
    double ts = 0;
    cv::Mat g(kH, kW, CV_32F);
    bool ok = fread(hdr, sizeof hdr, 1, f) == 1 && hdr[0] == kMagic && hdr[1] == uint32_t(kW) &&
              hdr[2] == uint32_t(kH) && fread(&ts, sizeof ts, 1, f) == 1 &&
              fread(g.data, sizeof(float), size_t(kW * kH), f) == size_t(kW * kH);
    fclose(f);
    if (ok) {
        grid_ = g;
        last_decay_ = ts;
    }
    return ok;
}

std::vector<Polygon> SitLearner::from_sits(const cv::Mat &grid) {
    std::vector<Polygon> out;
    double maxv = 0;
    cv::minMaxLoc(grid, nullptr, &maxv);
    if (maxv < 30)  // less than ~30 s of sitting in total: nothing learned yet
        return out;
    cv::Mat g, seats, groups;
    cv::GaussianBlur(grid, g, {3, 3}, 0);
    cv::threshold(g, seats, maxv * 0.08, 255, cv::THRESH_BINARY);
    seats.convertTo(seats, CV_8U);
    // Seats of one table lie within ~10 cells (6 % of the width) of each
    // other: group by proximity, then outline the actual seat cells.
    cv::dilate(seats, groups, cv::getStructuringElement(cv::MORPH_ELLIPSE, {11, 11}));
    cv::Mat labels;
    int n = cv::connectedComponents(groups, labels, 8, CV_32S);
    std::vector<std::vector<cv::Point2f>> pts(static_cast<size_t>(n));
    for (int y = 0; y < seats.rows; ++y)
        for (int x = 0; x < seats.cols; ++x)
            if (seats.at<uint8_t>(y, x))
                pts[size_t(labels.at<int>(y, x))].emplace_back(x + 0.5f, y + 0.5f);
    for (int i = 1; i < n; ++i) {
        if (pts[size_t(i)].size() < 3)
            continue;  // one or two cells: noise or a single bar stool
        out.push_back(hull_polygon(pts[size_t(i)], 1.f / kW, 1.f / kH, 2.0f));
    }
    return out;
}

std::vector<Polygon> SitLearner::from_reference(const cv::Mat &bgr) {
    std::vector<Polygon> out;
    if (bgr.empty())
        return out;
    cv::Mat gray, edges;
    cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
    cv::GaussianBlur(gray, gray, {5, 5}, 0);
    cv::Canny(gray, edges, 40, 120);
    cv::morphologyEx(edges, edges, cv::MORPH_CLOSE, cv::getStructuringElement(cv::MORPH_ELLIPSE, {5, 5}));
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(edges, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    const double frame = double(bgr.cols) * bgr.rows;
    for (auto &c : contours) {
        std::vector<cv::Point> hull;
        cv::convexHull(c, hull);
        double ha = cv::contourArea(hull);
        if (ha < frame * 0.003 || ha > frame * 0.08)
            continue;
        // Table tops are compact, convex shapes.
        double solidity = cv::contourArea(c) / std::max(ha, 1.0);
        cv::RotatedRect rr = cv::minAreaRect(hull);
        double aspect = std::max(rr.size.width, rr.size.height) / std::max(1.f, std::min(rr.size.width, rr.size.height));
        if (solidity < 0.6 || aspect > 4)
            continue;
        std::vector<cv::Point2f> pts;
        for (auto &p : hull)
            pts.emplace_back(float(p.x), float(p.y));
        // Grow by ~4% of the frame width to include the chairs.
        out.push_back(hull_polygon(pts, 1.f / bgr.cols, 1.f / bgr.rows, bgr.cols * 0.04f));
    }
    return out;
}

std::vector<Polygon> SitLearner::suggest(const cv::Mat &reference_bgr, const std::vector<TableZone> &existing) const {
    // Seats already inside a zone are accounted for. Blank them out first so
    // they can't chain neighbouring tables into one big cluster.
    cv::Mat g = grid();
    for (auto &z : existing) {
        std::vector<cv::Point> pts;
        for (auto &p : z.poly)
            pts.emplace_back(int(std::lround(p.x * kW)), int(std::lround(p.y * kH)));
        if (pts.size() >= 3)
            cv::fillPoly(g, std::vector<std::vector<cv::Point>>{pts}, cv::Scalar(0));
    }
    std::vector<Polygon> cand = from_sits(g);
    for (auto &p : from_reference(reference_bgr)) {
        bool dup = false;
        for (auto &q : cand)
            dup |= overlaps(p, q);
        if (!dup)
            cand.push_back(p);
    }
    std::vector<Polygon> out;
    for (auto &p : cand) {
        bool covered = false;
        for (auto &z : existing)
            covered |= overlaps(p, z.poly);
        if (!covered && p.size() >= 3)
            out.push_back(p);
    }
    return out;
}

} // namespace ma
