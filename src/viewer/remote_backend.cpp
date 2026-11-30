// SPDX-License-Identifier: BSD-2-Clause
#include "remote_backend.h"

#include "../core/clock.h"
#include "../core/log.h"
#include "../web/json.h"

#include <ucl.h>

#include <poll.h>
#include <sys/filio.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace ma::view {

RemoteBackend::~RemoteBackend() {
    if (fd_ >= 0)
        close(fd_);
}

bool RemoteBackend::connect(const std::string &path, double timeout_s, std::string &err) {
    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    if (path.size() >= sizeof sa.sun_path)
        return err = "socket path too long", false;
    strlcpy(sa.sun_path, path.c_str(), sizeof sa.sun_path);
    fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0 || ::connect(fd_, reinterpret_cast<sockaddr *>(&sa), SUN_LEN(&sa)) != 0) {
        err = path + ": " + strerror(errno) +
              (errno == EACCES ? " (viewers need group messanalyser-view; full control also needs group messanalyser)" : "");
        return false;
    }
    alive_ = true;
    int fl = 1;
    ioctl(fd_, FIONBIO, &fl);  // never block (fill() reads until EAGAIN)
    const double deadline = mono_now() + timeout_s;
    while (!hello_ && alive_ && mono_now() < deadline) {
        pollfd p{fd_, POLLIN, 0};
        if (poll(&p, 1, 100) > 0)
            pump();
    }
    if (!hello_) {
        err = alive_ ? "no answer from the service" : "the service refused the connection (not in an allowed group?)";
        return false;
    }
    return true;
}

void RemoteBackend::flush() {
    if (alive_ && !out_.flush(fd_))
        alive_ = false;
}

void RemoteBackend::pump() {
    if (!alive_)
        return;
    pollfd p{fd_, POLLIN, 0};
    if (poll(&p, 1, 0) > 0 && !in_.fill(fd_)) {
        alive_ = false;
        return;
    }
    Header h;
    std::string payload;
    while (in_.next(h, payload))
        on_message(h, payload);
    flush();
}

void RemoteBackend::on_message(const Header &h, const std::string &payload) {
    const size_t cam = h.cam;
    switch (Msg(h.type)) {
    case Msg::Hello: {
        Json js(payload);
        if (!js.ok() || int(js.num("version")) != kVersion) {
            alive_ = false;
            LOGE("viewer: incompatible service protocol");
            return;
        }
        read_only_ = js.str("role") != "rw";
        cams_.clear();
        const ucl_object_t *arr = ucl_object_lookup(js.root, "cameras");
        ucl_object_iter_t it = nullptr;
        const ucl_object_t *e;
        while (arr && (e = ucl_object_iterate(arr, &it, true))) {
            const char *id = nullptr, *name = nullptr;
            ucl_object_tostring_safe(ucl_object_lookup(e, "id"), &id);
            ucl_object_tostring_safe(ucl_object_lookup(e, "name"), &name);
            cams_.push_back({id ? id : "", name ? name : ""});
        }
        const size_t n = cams_.size();
        shm_.resize(n);
        scenes_.assign(n, nullptr);
        masks_.assign(n, cv::Mat());
        status_.assign(n, {});
        zones_.assign(n, {});
        hello_ = true;
        break;
    }
    case Msg::Shm: {
        if (cam >= shm_.size() || in_.fds.empty())
            return;
        int fd = in_.fds.front();
        in_.fds.pop_front();
        auto r = std::make_unique<ShmReader>();
        std::string err;
        if (r->map(fd, err))
            shm_[cam] = std::move(r);
        else
            LOGE("viewer: camera %zu: %s", cam, err.c_str());
        break;
    }
    case Msg::Scene: {
        if (cam >= scenes_.size())
            return;
        auto s = std::make_shared<SceneState>();
        if (decode_scene(payload, *s)) {
            if (want_mask_)
                s->fg_mask = masks_[cam];
            scenes_[cam] = std::move(s);
        }
        break;
    }
    case Msg::Mask: {
        if (cam >= masks_.size() || payload.size() < 8)
            return;
        uint32_t wh[2];
        memcpy(wh, payload.data(), sizeof wh);
        if (payload.size() != 8 + size_t(wh[0]) * wh[1])
            return;
        cv::Mat m(int(wh[1]), int(wh[0]), CV_8UC1);
        memcpy(m.data, payload.data() + 8, m.total());
        masks_[cam] = m;  // attached to the next scene
        break;
    }
    case Msg::Status: {
        Json js(payload);
        ucl_object_iter_t it = nullptr;
        const ucl_object_t *e;
        size_t i = 0;
        while (js.root && (e = ucl_object_iterate(js.root, &it, true)) && i < status_.size()) {
            const char *st = nullptr;
            double fps = 0;
            bool conn = false;
            ucl_object_tostring_safe(ucl_object_lookup(e, "status"), &st);
            ucl_object_todouble_safe(ucl_object_lookup(e, "fps"), &fps);
            ucl_object_toboolean_safe(ucl_object_lookup(e, "connected"), &conn);
            status_[i++] = {st ? st : "", fps, conn};
        }
        break;
    }
    case Msg::Zones:
        if (cam < zones_.size())
            decode_zones(payload, zones_[cam]);
        break;
    case Msg::Alerts:
        decode_alerts(payload, alerts_);
        break;
    case Msg::Heat: {
        if (payload.size() < 8)
            return;
        uint32_t wh[2];
        memcpy(wh, payload.data(), sizeof wh);
        if (payload.size() != 8 + size_t(wh[0]) * wh[1] * 4)
            return;
        ui::HeatImage img;
        img.w = int(wh[0]);
        img.h = int(wh[1]);
        img.rgba.assign(payload.begin() + 8, payload.end());
        heat_[cam] = std::move(img);
        break;
    }
    case Msg::Suggest: {
        std::vector<Polygon> p;
        if (decode_polygons(payload, p))
            suggestions_[cam] = std::move(p);
        break;
    }
    case Msg::Text: {
        Json js(payload);
        if (js.ok())
            msgs_.push_back(js.str("text"));
        break;
    }
    default:
        break;
    }
}

bool RemoteBackend::frame(size_t cam, uint64_t &last, ui::FrameRef &out) {
    if (cam >= shm_.size() || !shm_[cam])
        return false;
    ShmFrame f;
    if (!shm_[cam]->latest(last, f))
        return false;
    out = ui::FrameRef{};
    out.width = f.width;
    out.height = f.height;
    out.nv12 = false;
    out.colorspace = f.colorspace;
    out.planes[0] = f.y;
    out.planes[1] = f.u;
    out.planes[2] = f.v;
    out.pitches[0] = f.width;
    out.pitches[1] = out.pitches[2] = f.width / 2;
    out.token = (uint64_t(f.slot) << 56) | f.seq;
    return true;
}

bool RemoteBackend::frame_still_valid(size_t cam, const ui::FrameRef &f) const {
    if (cam >= shm_.size() || !shm_[cam])
        return false;
    ShmFrame sf;
    sf.slot = unsigned(f.token >> 56);
    sf.seq = f.token & ((uint64_t(1) << 56) - 1);
    return shm_[cam]->still_valid(sf);
}

std::shared_ptr<const SceneState> RemoteBackend::scene(size_t cam) {
    return cam < scenes_.size() ? scenes_[cam] : nullptr;
}

ui::CameraStatus RemoteBackend::status(size_t cam) {
    return cam < status_.size() ? status_[cam] : ui::CameraStatus{};
}

void RemoteBackend::want_mask(bool on) {
    want_mask_ = on;
    JsonWriter j;
    j.begin_object().kv("mask", on).end_object();
    out_.push(Msg::Subscribe, 0, j.take());
    flush();
}

std::vector<TableZone> RemoteBackend::zones(size_t cam) {
    return cam < zones_.size() ? zones_[cam] : std::vector<TableZone>{};
}

void RemoteBackend::cmd(size_t cam, const std::string &json) {
    out_.push(Msg::Cmd, uint16_t(cam), json);
    flush();
}

void RemoteBackend::set_zones(size_t cam, const std::vector<TableZone> &zones) {
    if (cam < zones_.size())
        zones_[cam] = zones;  // optimistic; the service confirms with ZONES
    JsonWriter j;
    j.begin_object().kv("cmd", "set_zones").kv("zones", encode_zones(zones)).end_object();
    cmd(cam, j.take());
}

void RemoteBackend::reset_table(size_t cam, const std::string &table) {
    JsonWriter j;
    j.begin_object().kv("cmd", "reset").kv("table", table).end_object();
    cmd(cam, j.take());
}

void RemoteBackend::capture_reference(size_t cam) { cmd(cam, R"({"cmd":"reference"})"); }

void RemoteBackend::sample_uniform(size_t cam, Point p) {
    JsonWriter j;
    j.begin_object().kv("cmd", "uniform").kv("x", double(p.x), 5).kv("y", double(p.y), 5).end_object();
    cmd(cam, j.take());
}

void RemoteBackend::clear_uniform(size_t cam) { cmd(cam, R"({"cmd":"clear_uniform"})"); }

void RemoteBackend::acknowledge(uint64_t id) {
    JsonWriter j;
    j.begin_object().kv("cmd", "ack").kv("id", int64_t(id)).end_object();
    cmd(0, j.take());
}

void RemoteBackend::request_heatmap(size_t cam, HeatGroup g, HeatWindow w) {
    JsonWriter j;
    j.begin_object().kv("cmd", "heat").kv("group", to_string(g)).kv("window", to_string(w)).end_object();
    cmd(cam, j.take());
}

std::optional<ui::HeatImage> RemoteBackend::take_heatmap(size_t cam) {
    auto it = heat_.find(cam);
    if (it == heat_.end())
        return std::nullopt;
    auto h = std::move(it->second);
    heat_.erase(it);
    return h;
}

void RemoteBackend::request_suggestions(size_t cam) { cmd(cam, R"({"cmd":"suggest"})"); }

std::optional<std::vector<Polygon>> RemoteBackend::take_suggestions(size_t cam) {
    auto it = suggestions_.find(cam);
    if (it == suggestions_.end())
        return std::nullopt;
    auto s = std::move(it->second);
    suggestions_.erase(it);
    return s;
}

std::vector<std::string> RemoteBackend::take_messages() {
    std::vector<std::string> out;
    out.swap(msgs_);
    return out;
}

} // namespace ma::view
