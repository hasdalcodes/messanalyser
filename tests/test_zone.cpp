// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/scene/zone.h"

#include <unistd.h>

#include <cstdlib>
#include <string>

using namespace ma;

namespace {

std::string tmp_path() {
    char buf[] = "/tmp/ma-zones-XXXXXX";
    int fd = mkstemp(buf);
    close(fd);
    return buf;
}

} // namespace

TEST(zone_roundtrip_with_ignore_and_overrides) {
    std::string path = tmp_path();
    {
        ZoneStore s(path);
        TableZone t;
        t.id = "T1";
        t.name = "Window \"booth\"";  // quoting must survive
        t.poly = {{0.1f, 0.2f}, {0.3f, 0.2f}, {0.3f, 0.4f}};
        t.arrive_s = 15;
        TableZone x;
        x.id = "X1";
        x.kind = ZoneKind::Ignore;
        x.name = "TV";
        x.poly = {{0.5f, 0.f}, {0.6f, 0.f}, {0.6f, 0.1f}, {0.5f, 0.1f}};
        s.set("cam1", {t, x});
        std::string err;
        CHECK(s.save(err));
    }
    ZoneStore r(path);
    std::string err;
    CHECK(r.load(err));
    auto z = r.get("cam1");
    CHECK_EQ(int(z.size()), 2);
    if (z.size() == 2) {
        CHECK(z[0].id == "T1");
        CHECK(z[0].kind == ZoneKind::Table);
        CHECK(z[0].name == "Window \"booth\"");
        CHECK_NEAR(z[0].arrive_s, 15, 1e-9);
        CHECK_NEAR(z[0].leave_s, -1, 1e-9);
        CHECK_EQ(int(z[0].poly.size()), 3);
        CHECK_NEAR(z[0].poly[2].y, 0.4, 1e-4);
        CHECK(z[1].id == "X1");
        CHECK(z[1].kind == ZoneKind::Ignore);
    }
    unlink(path.c_str());
}

TEST(zone_missing_file_is_empty) {
    ZoneStore s("/nonexistent/dir/zones.ucl");
    std::string err;
    CHECK(s.load(err));
    CHECK(s.get("cam1").empty());
}

TEST(zone_next_id_per_kind) {
    std::vector<TableZone> zs(3);
    zs[0].id = "T1";
    zs[1].id = "T3";
    zs[2].id = "X1";
    CHECK(ZoneStore::next_id(zs, ZoneKind::Table) == "T2");
    CHECK(ZoneStore::next_id(zs, ZoneKind::Ignore) == "X2");
}
