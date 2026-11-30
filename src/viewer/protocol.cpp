// SPDX-License-Identifier: BSD-2-Clause
#include "protocol.h"

#include "../web/json.h"

#include <ucl.h>

#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace ma::view {

// ---- framing ------------------------------------------------------------------

void OutQueue::push(Msg type, uint16_t cam, const void *data, size_t len, int fd) {
    Header h{uint32_t(len), uint16_t(type), cam};
    Item it;
    it.bytes.reserve(sizeof h + len);
    it.bytes.append(reinterpret_cast<const char *>(&h), sizeof h);
    it.bytes.append(static_cast<const char *>(data), len);
    it.fd = fd;
    bytes += it.bytes.size();
    items.push_back(std::move(it));
}

bool OutQueue::flush(int sock) {
    while (!items.empty()) {
        Item &it = items.front();
        ssize_t n;
        if (it.fd >= 0 && it.off == 0) {
            iovec iov{it.bytes.data(), it.bytes.size()};
            char cbuf[CMSG_SPACE(sizeof(int))];
            memset(cbuf, 0, sizeof cbuf);
            msghdr mh{};
            mh.msg_iov = &iov;
            mh.msg_iovlen = 1;
            mh.msg_control = cbuf;
            mh.msg_controllen = sizeof cbuf;
            cmsghdr *cm = CMSG_FIRSTHDR(&mh);
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cm), &it.fd, sizeof(int));
            n = sendmsg(sock, &mh, MSG_NOSIGNAL);
        } else {
            n = send(sock, it.bytes.data() + it.off, it.bytes.size() - it.off, MSG_NOSIGNAL);
        }
        if (n < 0)
            return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
        if (it.fd >= 0) {  // the descriptor went with the first byte
            close(it.fd);
            it.fd = -1;
        }
        it.off += size_t(n);
        bytes -= size_t(n);
        if (it.off < it.bytes.size())
            return true;  // partial write: wait for writability
        items.pop_front();
    }
    return true;
}

OutQueue::~OutQueue() {
    for (auto &it : items)
        if (it.fd >= 0)
            close(it.fd);
}

bool InBuffer::fill(int sock) {
    char buf[65536];
    for (;;) {
        iovec iov{buf, sizeof buf};
        char cbuf[CMSG_SPACE(sizeof(int) * 4)];
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = cbuf;
        mh.msg_controllen = sizeof cbuf;
        ssize_t n = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC);
        if (n < 0)
            return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
        if (n == 0)
            return false;  // peer closed
        for (cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
            if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
                continue;
            size_t count = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < count; ++i) {
                int fd;
                memcpy(&fd, CMSG_DATA(cm) + i * sizeof(int), sizeof fd);
                fds.push_back(fd);
            }
        }
        data.append(buf, size_t(n));
        if (data.size() > size_t(kMaxPayload) * 2)
            return false;  // misbehaving peer
    }
}

bool InBuffer::next(Header &h, std::string &payload) {
    if (data.size() < sizeof h)
        return false;
    memcpy(&h, data.data(), sizeof h);
    if (h.len > kMaxPayload) {
        data.clear();  // protocol error; the caller drops the connection on EOF
        return false;
    }
    if (data.size() < sizeof h + h.len)
        return false;
    payload.assign(data, sizeof h, h.len);
    data.erase(0, sizeof h + h.len);
    return true;
}

InBuffer::~InBuffer() {
    for (int fd : fds)
        close(fd);
}

// ---- JSON helpers -------------------------------------------------------------

Json::Json(const std::string &text) {
    ucl_parser *p = ucl_parser_new(UCL_PARSER_NO_IMPLICIT_ARRAYS);
    if (ucl_parser_add_chunk_full(p, reinterpret_cast<const unsigned char *>(text.data()), text.size(), 0,
                                  UCL_DUPLICATE_APPEND, UCL_PARSE_UCL))  // JSON is a subset of UCL
        root = ucl_parser_get_object(p);
    ucl_parser_free(p);
}

Json::~Json() {
    if (root)
        ucl_object_unref(root);
}

namespace {

std::string ostr(const ucl_object_t *o, const char *key, const std::string &def = {}) {
    const ucl_object_t *v = o ? ucl_object_lookup(o, key) : nullptr;
    const char *s;
    return v && ucl_object_tostring_safe(v, &s) ? std::string(s) : def;
}

double onum(const ucl_object_t *o, const char *key, double def = 0) {
    const ucl_object_t *v = o ? ucl_object_lookup(o, key) : nullptr;
    double d;
    return v && ucl_object_todouble_safe(v, &d) ? d : def;
}

bool obool(const ucl_object_t *o, const char *key, bool def = false) {
    const ucl_object_t *v = o ? ucl_object_lookup(o, key) : nullptr;
    bool b;
    return v && ucl_object_toboolean_safe(v, &b) ? b : def;
}

template <typename F> void each(const ucl_object_t *arr, F f) {
    if (!arr)
        return;
    ucl_object_iter_t it = nullptr;
    const ucl_object_t *e;
    while ((e = ucl_object_iterate(arr, &it, true)))
        f(e);
}

double at(const ucl_object_t *arr, unsigned i) {
    const ucl_object_t *v = ucl_array_find_index(arr, i);
    double d = 0;
    if (v)
        ucl_object_todouble_safe(v, &d);
    return d;
}

void write_poly(JsonWriter &j, const Polygon &p) {
    j.begin_array();
    for (auto &q : p)
        j.begin_array().value(double(q.x), 5).value(double(q.y), 5).end_array();
    j.end_array();
}

Polygon read_poly(const ucl_object_t *arr) {
    Polygon p;
    each(arr, [&](const ucl_object_t *pt) { p.push_back({float(at(pt, 0)), float(at(pt, 1))}); });
    return p;
}

} // namespace

std::string Json::str(const char *key, const std::string &def) const { return ostr(root, key, def); }
double Json::num(const char *key, double def) const { return onum(root, key, def); }
bool Json::flag(const char *key, bool def) const { return obool(root, key, def); }

// ---- scene --------------------------------------------------------------------

std::string encode_scene(const SceneState &s) {
    JsonWriter j;
    j.begin_object()
        .kv("camera", s.camera)
        .kv("t", s.t, 6)
        .kv("fps", s.analysis_fps, 2)
        .kv("ms", s.analysis_ms, 2)
        .kv("detector", s.detector)
        .kv("tracker", s.tracker)
        .kv("people", s.people)
        .kv("staff", s.staff)
        .kv("occupied", s.occupied)
        .kv("reference", s.reference)
        .kv("uniform", s.uniform);
    j.key("tables").begin_array();
    for (auto &t : s.tables) {
        j.begin_object()
            .kv("id", t.id)
            .kv("name", t.name)
            .kv("state", int(t.state))
            .kv("count", t.count)
            .kv("raw", t.raw_count)
            .kv("seats", t.seats)
            .kv("over", t.over_seats)
            .kv("dropping", t.dropping)
            .kv("zoom", t.zoom)
            .kv("dwell", t.dwell, 2)
            .kv("has_staff", t.since_staff.has_value())
            .kv("since_staff", t.since_staff.value_or(0), 2)
            .kv("visited", t.staff_visited)
            .kv("cleaning", t.cleaning_for, 2)
            .kv("alerts", int64_t(t.alerts))
            .kv("unacked", int64_t(t.alerts_unacked));
        j.key("poly");
        write_poly(j, t.poly);
        j.end_object();
    }
    j.end_array();
    j.key("tracks").begin_array();
    for (auto &tk : s.tracks) {
        j.begin_array()
            .value(tk.id)
            .value(double(tk.box.x), 5).value(double(tk.box.y), 5)
            .value(double(tk.box.w), 5).value(double(tk.box.h), 5)
            .value(double(tk.vel.x), 5).value(double(tk.vel.y), 5)
            .value(tk.staff)
            .value(tk.confirmed)
            .value(double(tk.staff_score), 3)
            .end_array();
    }
    j.end_array();
    j.key("ignore").begin_array();
    for (auto &p : s.ignore)
        write_poly(j, p);
    j.end_array();
    j.key("staff_zones").begin_array();
    for (auto &p : s.staff_zones)
        write_poly(j, p);
    j.end_array();
    j.end_object();
    return j.take();
}

bool decode_scene(const std::string &json, SceneState &s) {
    Json js(json);
    if (!js.ok())
        return false;
    const ucl_object_t *r = js.root;
    s.camera = ostr(r, "camera");
    s.t = onum(r, "t");
    s.analysis_fps = onum(r, "fps");
    s.analysis_ms = onum(r, "ms");
    s.detector = ostr(r, "detector");
    s.tracker = ostr(r, "tracker");
    s.people = int(onum(r, "people"));
    s.staff = int(onum(r, "staff"));
    s.occupied = int(onum(r, "occupied"));
    s.reference = obool(r, "reference");
    s.uniform = obool(r, "uniform");
    each(ucl_object_lookup(r, "tables"), [&](const ucl_object_t *o) {
        TableView t;
        t.id = ostr(o, "id");
        t.name = ostr(o, "name");
        t.state = TableState(int(onum(o, "state")));
        t.count = int(onum(o, "count"));
        t.raw_count = int(onum(o, "raw"));
        t.seats = int(onum(o, "seats"));
        t.over_seats = obool(o, "over");
        t.dropping = int(onum(o, "dropping"));
        t.zoom = obool(o, "zoom");
        t.dwell = onum(o, "dwell");
        if (obool(o, "has_staff"))
            t.since_staff = onum(o, "since_staff");
        t.staff_visited = obool(o, "visited");
        t.cleaning_for = onum(o, "cleaning");
        t.alerts = uint32_t(onum(o, "alerts"));
        t.alerts_unacked = uint32_t(onum(o, "unacked"));
        t.poly = read_poly(ucl_object_lookup(o, "poly"));
        s.tables.push_back(std::move(t));
    });
    each(ucl_object_lookup(r, "tracks"), [&](const ucl_object_t *a) {
        TrackView v;
        v.id = int(at(a, 0));
        v.box = {float(at(a, 1)), float(at(a, 2)), float(at(a, 3)), float(at(a, 4))};
        v.vel = {float(at(a, 5)), float(at(a, 6))};
        bool b = false;
        if (auto *e = ucl_array_find_index(a, 7))
            ucl_object_toboolean_safe(e, &b);
        v.staff = b;
        b = false;
        if (auto *e = ucl_array_find_index(a, 8))
            ucl_object_toboolean_safe(e, &b);
        v.confirmed = b;
        v.staff_score = float(at(a, 9));
        s.tracks.push_back(v);
    });
    each(ucl_object_lookup(r, "ignore"), [&](const ucl_object_t *p) { s.ignore.push_back(read_poly(p)); });
    each(ucl_object_lookup(r, "staff_zones"), [&](const ucl_object_t *p) { s.staff_zones.push_back(read_poly(p)); });
    return true;
}

// ---- zones / alerts / polygons ------------------------------------------------

std::string encode_zones(const std::vector<TableZone> &zones) {
    JsonWriter j;
    j.begin_array();
    for (auto &z : zones) {
        j.begin_object()
            .kv("id", z.id)
            .kv("kind", int(z.kind))
            .kv("name", z.name)
            .kv("arrive_s", z.arrive_s, 3)
            .kv("leave_s", z.leave_s, 3)
            .kv("count_drop_s", z.count_drop_s, 3)
            .kv("seats", z.seats)
            .kv("zoom", z.zoom);
        j.key("overrides").begin_object();
        for (auto &[k, v] : z.alert_overrides)
            j.kv(k, v, 3);
        j.end_object();
        j.key("poly");
        write_poly(j, z.poly);
        j.end_object();
    }
    j.end_array();
    return j.take();
}

bool decode_zones(const std::string &json, std::vector<TableZone> &out) {
    Json js(json);
    if (!js.ok())
        return false;
    out.clear();
    each(js.root, [&](const ucl_object_t *o) {
        TableZone z;
        z.id = ostr(o, "id");
        int k = int(onum(o, "kind"));
        z.kind = k == 1 ? ZoneKind::Ignore : k == 2 ? ZoneKind::Staff : ZoneKind::Table;
        z.name = ostr(o, "name", z.id);
        z.arrive_s = onum(o, "arrive_s", -1);
        z.leave_s = onum(o, "leave_s", -1);
        z.count_drop_s = onum(o, "count_drop_s", -1);
        z.seats = int(onum(o, "seats"));
        z.zoom = obool(o, "zoom");
        ucl_object_iter_t it = nullptr;
        const ucl_object_t *e;
        const ucl_object_t *ov = ucl_object_lookup(o, "overrides");
        while (ov && (e = ucl_object_iterate(ov, &it, true))) {
            double d;
            if (ucl_object_todouble_safe(e, &d))
                z.alert_overrides[ucl_object_key(e)] = d;
        }
        z.poly = read_poly(ucl_object_lookup(o, "poly"));
        if (!z.id.empty() && z.poly.size() >= 3)
            out.push_back(std::move(z));
    });
    return true;
}

std::string encode_alerts(const std::vector<Alert> &alerts) {
    JsonWriter j;
    j.begin_array();
    for (auto &a : alerts)
        j.begin_object()
            .kv("id", int64_t(a.id))
            .kv("camera", a.camera)
            .kv("table", a.table)
            .kv("type", int(a.type))
            .kv("raised", a.raised_ms)
            .kv("acked", a.acked)
            .kv("by", a.acked_by)
            .kv("message", a.message)
            .end_object();
    j.end_array();
    return j.take();
}

bool decode_alerts(const std::string &json, std::vector<Alert> &out) {
    Json js(json);
    if (!js.ok())
        return false;
    out.clear();
    each(js.root, [&](const ucl_object_t *o) {
        Alert a;
        a.id = uint64_t(onum(o, "id"));
        a.camera = ostr(o, "camera");
        a.table = ostr(o, "table");
        a.type = AlertType(int(onum(o, "type")));
        a.raised_ms = int64_t(onum(o, "raised"));
        a.acked = obool(o, "acked");
        a.acked_by = ostr(o, "by");
        a.message = ostr(o, "message");
        out.push_back(std::move(a));
    });
    return true;
}

std::string encode_polygons(const std::vector<Polygon> &p) {
    JsonWriter j;
    j.begin_array();
    for (auto &q : p)
        write_poly(j, q);
    j.end_array();
    return j.take();
}

bool decode_polygons(const std::string &json, std::vector<Polygon> &out) {
    Json js(json);
    if (!js.ok())
        return false;
    out.clear();
    each(js.root, [&](const ucl_object_t *p) { out.push_back(read_poly(p)); });
    return true;
}

} // namespace ma::view
