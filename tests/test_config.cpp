// SPDX-License-Identifier: BSD-2-Clause
// Config defaults that depend on other settings, and deprecation warnings.
#include "test.h"
#include "../src/core/config.h"

#include <unistd.h>

#include <cstdio>

using namespace ma;

namespace {

bool load(const char *text, Config &c, std::string &err) {
    char path[] = "/tmp/ma-conf-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        return false;
    FILE *f = fdopen(fd, "w");
    fputs(text, f);
    fclose(f);
    bool ok = load_config(path, c, err);
    unlink(path);
    return ok;
}

const CameraConfig *cam(const Config &c, const std::string &id) {
    for (auto &x : c.cameras)
        if (x.id == id)
            return &x;
    return nullptr;
}

} // namespace

TEST(tracker_default_follows_detector) {
    Config c;
    std::string err;
    CHECK(load("cameras {\n"
               "  a { url = \"a.mp4\"; detector = \"classical\"; }\n"
               "  b { url = \"b.mp4\"; detector = \"cnn\"; }\n"
               "  h { url = \"h.mp4\"; detector = \"hybrid\"; }\n"
               "  s { url = \"s.mp4\"; detector = \"cnn\"; tracker = \"sort\"; }\n"
               "}\n",
               c, err));
    CHECK(err.empty());
    auto *a = cam(c, "a"), *b = cam(c, "b"), *h = cam(c, "h"), *s = cam(c, "s");
    CHECK(a && b && h && s);
    if (a && b && h && s) {
        CHECK(a->tracker == "centroid" && a->tracker_auto);
        CHECK(b->tracker == "bytetrack" && b->tracker_auto);
        CHECK(h->tracker == "bytetrack");
        CHECK(s->tracker == "sort" && !s->tracker_auto);
        CHECK(a->anchor == "seat");
    }
    CHECK(c.warnings.empty());
}

TEST(defaults_block_tracker_applies) {
    Config c;
    std::string err;
    CHECK(load("defaults { tracker = \"sort\"; }\n"
               "cameras { a { url = \"a.mp4\"; detector = \"cnn\"; } }\n",
               c, err));
    if (!c.cameras.empty())
        CHECK(c.cameras[0].tracker == "sort" && !c.cameras[0].tracker_auto);
}

TEST(old_count_stable_s_warns) {
    Config c;
    std::string err;
    CHECK(load("defaults { session { count_stable_s = 5; } }\n"
               "cameras { a { url = \"a.mp4\"; } }\n",
               c, err));
    CHECK_EQ(int(c.warnings.size()), 1);
}
