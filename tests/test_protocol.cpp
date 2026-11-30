// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/viewer/protocol.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace ma;
using namespace ma::view;

TEST(protocol_scene_roundtrip) {
    SceneState s;
    s.camera = "hall6";
    s.t = 1234.5;
    s.detector = "hybrid · cnn 3/s";
    s.people = 7;
    s.reference = true;
    TableView t;
    t.id = "T1";
    t.name = "Window \"booth\"";
    t.state = TableState::Vacating;
    t.count = 3;
    t.dwell = 615.25;
    t.since_staff = 42.5;
    t.staff_visited = true;
    t.alerts = 5;
    t.alerts_unacked = 4;
    t.poly = {{0.1f, 0.2f}, {0.3f, 0.2f}, {0.3f, 0.4f}};
    s.tables.push_back(t);
    TrackView v;
    v.id = 17;
    v.box = {0.5f, 0.5f, 0.1f, 0.2f};
    v.staff = true;
    v.confirmed = true;
    s.tracks.push_back(v);
    s.ignore.push_back({{0, 0}, {0.1f, 0}, {0.1f, 0.1f}});

    SceneState d;
    CHECK(decode_scene(encode_scene(s), d));
    CHECK(d.camera == "hall6" && d.detector == s.detector && d.people == 7 && d.reference);
    CHECK_NEAR(d.t, 1234.5, 1e-6);
    CHECK_EQ(int(d.tables.size()), 1);
    if (!d.tables.empty()) {
        auto &x = d.tables[0];
        CHECK(x.name == t.name && x.state == TableState::Vacating && x.count == 3);
        CHECK(x.since_staff && std::fabs(*x.since_staff - 42.5) < 1e-6);
        CHECK(x.staff_visited && x.alerts == 5 && x.alerts_unacked == 4);
        CHECK_EQ(int(x.poly.size()), 3);
    }
    CHECK_EQ(int(d.tracks.size()), 1);
    CHECK(d.tracks[0].id == 17 && d.tracks[0].staff && d.tracks[0].confirmed);
    CHECK_EQ(int(d.ignore.size()), 1);
}

TEST(protocol_zones_alerts_polygons_roundtrip) {
    TableZone z;
    z.id = "S1";
    z.kind = ZoneKind::Staff;
    z.name = "Kitchen";
    z.poly = {{0, 0}, {1, 0}, {1, 1}};
    z.alert_overrides["long_stay_s"] = 1800;
    std::vector<TableZone> zs;
    CHECK(decode_zones(encode_zones({z}), zs));
    CHECK_EQ(int(zs.size()), 1);
    CHECK(zs[0].kind == ZoneKind::Staff && zs[0].alert_overrides["long_stay_s"] == 1800);
    CHECK(decode_zones("[]", zs) && zs.empty());

    Alert a;
    a.id = 9;
    a.camera = "c";
    a.type = AlertType::LongStay;
    a.acked = true;
    a.acked_by = "alice";
    std::vector<Alert> as;
    CHECK(decode_alerts(encode_alerts({a}), as));
    CHECK(as.size() == 1 && as[0].id == 9 && as[0].type == AlertType::LongStay && as[0].acked_by == "alice");

    std::vector<Polygon> ps;
    CHECK(decode_polygons(encode_polygons({{{0.1f, 0.1f}, {0.2f, 0.1f}, {0.2f, 0.2f}}}), ps));
    CHECK(ps.size() == 1 && ps[0].size() == 3);
}

TEST(protocol_framing_with_fd_over_socketpair) {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    fcntl(sv[0], F_SETFL, O_NONBLOCK);  // like the real server: never block on send
    fcntl(sv[1], F_SETFL, O_NONBLOCK);
    int pipefd[2];
    CHECK(pipe(pipefd) == 0);
    {
        OutQueue q;
        q.push(Msg::Hello, 0, std::string("{\"x\":1}"));
        q.push(Msg::Shm, 3, std::string("{}"), pipefd[1]);  // fd travels with this message
        std::string big(200000, 'z');
        q.push(Msg::Heat, 1, big);
        // Interleave sending and receiving (the big message exceeds the socket buffer).
        InBuffer in;
        Header h;
        std::string payload;
        std::vector<std::pair<Header, std::string>> got;
        for (int i = 0; i < 100 && got.size() < 3; ++i) {
            CHECK(q.flush(sv[0]));
            fd_set fs;
            FD_ZERO(&fs);
            FD_SET(sv[1], &fs);
            timeval tv{0, 10000};
            if (select(sv[1] + 1, &fs, nullptr, nullptr, &tv) > 0)
                in.fill(sv[1]);
            while (in.next(h, payload))
                got.push_back({h, payload});
        }
        CHECK_EQ(int(got.size()), 3);
        if (got.size() == 3) {
            CHECK(got[0].first.type == uint16_t(Msg::Hello) && got[0].second == "{\"x\":1}");
            CHECK(got[1].first.type == uint16_t(Msg::Shm) && got[1].first.cam == 3);
            CHECK(got[2].second.size() == 200000);
        }
        CHECK_EQ(int(in.fds.size()), 1);
        if (!in.fds.empty()) {
            // The received descriptor is the write end of our pipe.
            CHECK(write(in.fds.front(), "k", 1) == 1);
            char c = 0;
            CHECK(read(pipefd[0], &c, 1) == 1 && c == 'k');
        }
    }
    close(sv[0]);
    close(sv[1]);
    close(pipefd[0]);
}
