// SPDX-License-Identifier: BSD-2-Clause
// O(n^3) Hungarian algorithm with potentials (Jonker-Volgenant style
// shortest augmenting paths). Rectangular matrices are padded to square.
#include "tracker.h"

#include <limits>

namespace ma {

std::vector<int> hungarian(const std::vector<float> &cost, int rows, int cols, float max_cost) {
    std::vector<int> result(rows, -1);
    if (rows == 0 || cols == 0)
        return result;

    const int n = std::max(rows, cols);
    // Cost of a forbidden or padded cell: larger than any real assignment,
    // so the algorithm prefers real cells whenever possible.
    const double big = double(max_cost) * 2.0 + 1.0;
    auto c = [&](int i, int j) -> double {  // 1-based
        if (i > rows || j > cols)
            return big;
        double v = cost[size_t(i - 1) * cols + (j - 1)];
        return v > max_cost ? big : v;
    };

    const double inf = std::numeric_limits<double>::infinity();
    std::vector<double> u(n + 1, 0), v(n + 1, 0), minv(n + 1);
    std::vector<int> p(n + 1, 0), way(n + 1, 0);
    std::vector<char> used(n + 1);

    for (int i = 1; i <= n; ++i) {
        p[0] = i;
        int j0 = 0;
        std::fill(minv.begin(), minv.end(), inf);
        std::fill(used.begin(), used.end(), 0);
        do {
            used[j0] = 1;
            int i0 = p[j0], j1 = 0;
            double delta = inf;
            for (int j = 1; j <= n; ++j) {
                if (used[j])
                    continue;
                double cur = c(i0, j) - u[i0] - v[j];
                if (cur < minv[j]) {
                    minv[j] = cur;
                    way[j] = j0;
                }
                if (minv[j] < delta) {
                    delta = minv[j];
                    j1 = j;
                }
            }
            for (int j = 0; j <= n; ++j) {
                if (used[j]) {
                    u[p[j]] += delta;
                    v[j] -= delta;
                } else {
                    minv[j] -= delta;
                }
            }
            j0 = j1;
        } while (p[j0] != 0);
        do {
            int j1 = way[j0];
            p[j0] = p[j1];
            j0 = j1;
        } while (j0);
    }

    for (int j = 1; j <= n; ++j) {
        int i = p[j];
        if (i >= 1 && i <= rows && j <= cols &&
            cost[size_t(i - 1) * cols + (j - 1)] <= max_cost)
            result[i - 1] = j - 1;
    }
    return result;
}

} // namespace ma
