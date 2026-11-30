// SPDX-License-Identifier: BSD-2-Clause
// Minimal self-contained test runner (no framework dependency).
#pragma once

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace mt {

struct Case {
    const char *name;
    std::function<void()> fn;
};

inline std::vector<Case> &registry() {
    static std::vector<Case> r;
    return r;
}
inline int &failures() {
    static int f = 0;
    return f;
}

struct Reg {
    Reg(const char *n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};

} // namespace mt

#define MT_CAT2(a, b) a##b
#define MT_CAT(a, b) MT_CAT2(a, b)
#define TEST(name)                                                      \
    static void name();                                                 \
    static mt::Reg MT_CAT(reg_, name)(#name, name);                     \
    static void name()

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            ++mt::failures();                                           \
        }                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                  \
    do {                                                                \
        auto va_ = (a);                                                 \
        auto vb_ = (b);                                                 \
        if (!(va_ == vb_)) {                                            \
            std::fprintf(stderr, "  %s:%d: CHECK_EQ(%s, %s) failed: %s vs %s\n", __FILE__, \
                         __LINE__, #a, #b, std::to_string(va_).c_str(),  \
                         std::to_string(vb_).c_str());                  \
            ++mt::failures();                                           \
        }                                                               \
    } while (0)

#define CHECK_NEAR(a, b, eps) CHECK(std::fabs(double(a) - double(b)) <= (eps))
