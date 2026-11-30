// SPDX-License-Identifier: BSD-2-Clause
// Constant-velocity Kalman filter for bounding boxes, as used by DeepSORT /
// ByteTrack. State x = [cx, cy, a, h, vcx, vcy, va, vh] (a = w/h), measurement
// z = [cx, cy, a, h]. Velocities are per update step; noise scales with box
// height. Fixed-size, allocation-free, no external dependencies.
#pragma once

#include "../core/geometry.h"

#include <array>
#include <cmath>

namespace ma {

class BoxKalman {
public:
    using Vec8 = std::array<double, 8>;
    using Mat8 = std::array<std::array<double, 8>, 8>;

    void init(const Rect &r) {
        auto z = measure(r);
        for (int i = 0; i < 4; ++i) {
            x_[i] = z[i];
            x_[i + 4] = 0;
        }
        const double h = z[3];
        const double sd[8] = {2 * kPos * h, 2 * kPos * h, 1e-2, 2 * kPos * h,
                              10 * kVel * h, 10 * kVel * h, 1e-5, 10 * kVel * h};
        P_ = {};
        for (int i = 0; i < 8; ++i)
            P_[i][i] = sd[i] * sd[i];
    }

    // One step ahead. `freeze_height_velocity`: ByteTrack zeroes vh for lost tracks.
    void predict(bool freeze_height_velocity = false) {
        if (freeze_height_velocity)
            x_[7] = 0;
        for (int i = 0; i < 4; ++i)
            x_[i] += x_[i + 4];
        // P = F P F^T + Q, F = [[I, I], [0, I]].
        Mat8 fp{};
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 8; ++j)
                fp[i][j] = P_[i][j] + (i < 4 ? P_[i + 4][j] : 0);
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 8; ++j)
                P_[i][j] = fp[i][j] + (j < 4 ? fp[i][j + 4] : 0);
        const double h = x_[3];
        const double sd[8] = {kPos * h, kPos * h, 1e-2, kPos * h, kVel * h, kVel * h, 1e-5, kVel * h};
        for (int i = 0; i < 8; ++i)
            P_[i][i] += sd[i] * sd[i];
    }

    void update(const Rect &r) {
        auto z = measure(r);
        const double h = x_[3];
        const double rd[4] = {kPos * h, kPos * h, 1e-1, kPos * h};
        // S = H P H^T + R (top-left 4x4 of P plus R).
        double S[4][4];
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                S[i][j] = P_[i][j] + (i == j ? rd[i] * rd[i] : 0);
        double Si[4][4];
        if (!invert4(S, Si))
            return;
        // K = P H^T S^-1  (8x4).
        double K[8][4];
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j) {
                double s = 0;
                for (int k = 0; k < 4; ++k)
                    s += P_[i][k] * Si[k][j];
                K[i][j] = s;
            }
        double y[4];
        for (int i = 0; i < 4; ++i)
            y[i] = z[i] - x_[i];
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j)
                x_[i] += K[i][j] * y[j];
        // P = (I - K H) P.
        Mat8 np = P_;
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 8; ++j) {
                double s = 0;
                for (int k = 0; k < 4; ++k)
                    s += K[i][k] * P_[k][j];
                np[i][j] -= s;
            }
        P_ = np;
    }

    Rect box() const {
        double w = x_[2] * x_[3];
        return {float(x_[0] - w / 2), float(x_[1] - x_[3] / 2), float(w), float(x_[3])};
    }
    // Centre velocity in pixels per update step.
    Point velocity_per_step() const { return {float(x_[4]), float(x_[5])}; }

private:
    static constexpr double kPos = 1.0 / 20;
    static constexpr double kVel = 1.0 / 160;

    static std::array<double, 4> measure(const Rect &r) {
        double h = std::max(1.f, r.h);
        return {r.x + r.w / 2.0, r.y + r.h / 2.0, r.w / h, h};
    }

    // Gauss-Jordan with partial pivoting.
    static bool invert4(const double in[4][4], double out[4][4]) {
        double a[4][8];
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 8; ++j)
                a[i][j] = j < 4 ? in[i][j] : (j - 4 == i ? 1 : 0);
        for (int c = 0; c < 4; ++c) {
            int p = c;
            for (int r = c + 1; r < 4; ++r)
                if (std::fabs(a[r][c]) > std::fabs(a[p][c]))
                    p = r;
            if (std::fabs(a[p][c]) < 1e-12)
                return false;
            if (p != c)
                for (int j = 0; j < 8; ++j)
                    std::swap(a[p][j], a[c][j]);
            double d = a[c][c];
            for (int j = 0; j < 8; ++j)
                a[c][j] /= d;
            for (int r = 0; r < 4; ++r) {
                if (r == c)
                    continue;
                double f = a[r][c];
                for (int j = 0; j < 8; ++j)
                    a[r][j] -= f * a[c][j];
            }
        }
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                out[i][j] = a[i][j + 4];
        return true;
    }

    Vec8 x_{};
    Mat8 P_{};
};

} // namespace ma
