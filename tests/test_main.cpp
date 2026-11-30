// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"

#include <cstring>

int main(int argc, char **argv) {
    const char *filter = argc > 1 ? argv[1] : nullptr;
    int run = 0, failed_cases = 0;
    for (auto &c : mt::registry()) {
        if (filter && !std::strstr(c.name, filter))
            continue;
        int before = mt::failures();
        c.fn();
        ++run;
        bool ok = mt::failures() == before;
        if (!ok)
            ++failed_cases;
        std::printf("%s %s\n", ok ? "[ ok ]" : "[FAIL]", c.name);
    }
    std::printf("\n%d test(s), %d failed\n", run, failed_cases);
    return failed_cases ? 1 : 0;
}
