// SPDX-License-Identifier: BSD-2-Clause
#include "viewer_server.h"

#include "../core/clock.h"
#include "../core/log.h"
#include "../web/json.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <SDL3/SDL_pixels.h>

#include <grp.h>
#include <pthread_np.h>
#include <pwd.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/ucred.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <set>

namespace ma::view {

namespace {

constexpr size_t kMaxQueued = 4u << 20;  // drop scene updates for a viewer this far behind

int colorspace_of(const AVFrame *f) {
    if (f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P)
        return SDL_COLORSPACE_JPEG;
    if (f->colorspace == AVCOL_SPC_BT709)
        return SDL_COLORSPACE_BT709_LIMITED;
    return SDL_COLORSPACE_BT601_LIMITED;
}

std::string user_name(uid_t uid) {
    char buf[1024];
    passwd pw, *res = nullptr;
    if (getpwuid_r(uid, &pw, buf, sizeof buf, &res) == 0 && res)
        return res->pw_name;
    return "uid " + std::to_string(uid);
}

std::string text_msg(const std::string &t) {
    JsonWriter j;
    j.begin_object().kv("text", t).end_object();
    return j.take();
}

} // namespace

ViewerServer::ViewerServer(const ViewerConfig &cfg, std::vector<ViewerCamera> cams, ZoneStore &zones,
                           AlertManager *alerts)
    : cfg_(cfg), cams_(std::move(cams)), cam_state_(cams_.size()), zones_(zones), alerts_(alerts) {}

ViewerServer::~ViewerServer() { stop(); }

// The socket file belongs to the read-only group, so full-control users need
// both groups. Members of `group` missing from `readonly_group` cannot even
// open the socket; name them in the log.
void ViewerServer::warn_rw_without_ro() const {
    if (rw_gid_ == gid_t(-1) || ro_gid_ == gid_t(-1))
        return;
    std::set<std::string> rw, ro;
    if (group *g = getgrgid(rw_gid_))
        for (char **m = g->gr_mem; m && *m; ++m)
            rw.insert(*m);
    if (group *g = getgrgid(ro_gid_))
        for (char **m = g->gr_mem; m && *m; ++m)
            ro.insert(*m);
    setpwent();
    while (passwd *pw = getpwent()) {  // primary-group members are not in gr_mem
        if (pw->pw_gid == rw_gid_)
            rw.insert(pw->pw_name);
        if (pw->pw_gid == ro_gid_)
            ro.insert(pw->pw_name);
    }
    endpwent();
    const std::string self = user_name(getuid());
    for (const auto &u : rw)
        if (u != self && !ro.count(u))
            LOGW("viewer: %s is in group %s but not %s, so cannot open the socket; "
                 "add it with: pw groupmod %s -m %s",
                 u.c_str(), cfg_.group.c_str(), cfg_.readonly_group.c_str(),
                 cfg_.readonly_group.c_str(), u.c_str());
}

bool ViewerServer::start(std::string &err) {
    if (group *g = getgrnam(cfg_.group.c_str()))
        rw_gid_ = g->gr_gid;
    else
        LOGW("viewer: group '%s' does not exist; only root and the service user get full control",
             cfg_.group.c_str());
    if (group *g = getgrnam(cfg_.readonly_group.c_str()))
        ro_gid_ = g->gr_gid;
    warn_rw_without_ro();

    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    if (cfg_.socket.size() >= sizeof sa.sun_path)
        return err = "viewer.socket path too long", false;
    strlcpy(sa.sun_path, cfg_.socket.c_str(), sizeof sa.sun_path);
    struct stat sb;
    if (lstat(cfg_.socket.c_str(), &sb) == 0 && S_ISSOCK(sb.st_mode))
        unlink(cfg_.socket.c_str());  // stale socket from a previous run

    listen_fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    mode_t old = umask(0117);  // socket created 0660
    int r = listen_fd_ < 0 ? -1 : bind(listen_fd_, reinterpret_cast<sockaddr *>(&sa), SUN_LEN(&sa));
    umask(old);
    if (r != 0 || listen(listen_fd_, 16) != 0) {
        err = "viewer socket " + cfg_.socket + ": " + strerror(errno);
        return false;
    }
    chmod(cfg_.socket.c_str(), 0660);
    if (ro_gid_ != gid_t(-1) && chown(cfg_.socket.c_str(), uid_t(-1), ro_gid_) != 0)
        LOGW("viewer: cannot give %s to group %s: %s", cfg_.socket.c_str(), cfg_.readonly_group.c_str(),
             strerror(errno));

    kq_ = kqueue();
    struct kevent ev;
    EV_SET(&ev, listen_fd_, EVFILT_READ, EV_ADD, 0, 0, nullptr);
    if (kq_ < 0 || kevent(kq_, &ev, 1, nullptr, 0, nullptr) != 0) {
        err = std::string("kqueue: ") + strerror(errno);
        return false;
    }
    thread_ = std::thread([this] {
        pthread_set_name_np(pthread_self(), "ma-viewer");
        run();
    });
    LOGI("viewer: listening on %s", cfg_.socket.c_str());
    return true;
}

void ViewerServer::stop() {
    stop_ = true;
    if (thread_.joinable())
        thread_.join();
    clients_.clear();
    for (int *fd : {&listen_fd_, &kq_})
        if (*fd >= 0) {
            close(*fd);
            *fd = -1;
        }
    if (!cfg_.socket.empty())
        unlink(cfg_.socket.c_str());
}

void ViewerServer::run() {
    double last_slow = 0;
    struct kevent evs[64];
    while (!stop_) {
        timespec ts{0, 10'000'000};  // 10 ms: frame polling cadence
        int n = kevent(kq_, nullptr, 0, evs, 64, &ts);
        for (int i = 0; i < n; ++i) {
            int fd = int(evs[i].ident);
            if (fd == listen_fd_) {
                accept_client();
                continue;
            }
            auto it = clients_.find(fd);
            if (it == clients_.end())
                continue;
            Client &c = *it->second;
            if (evs[i].filter == EVFILT_READ) {
                if (!c.in.fill(fd) || (evs[i].flags & EV_EOF && c.in.data.empty())) {
                    drop(fd);
                    continue;
                }
                Header h;
                std::string payload;
                while (c.in.next(h, payload))
                    handle(c, h, payload);
            } else if (evs[i].filter == EVFILT_WRITE) {
                if (!c.out.flush(fd)) {
                    drop(fd);
                    continue;
                }
            }
        }
        tick();
        double now = mono_now();
        if (now - last_slow >= 1.0) {
            last_slow = now;
            tick_slow();
        }
        // Flush what was queued; watch for writability where it did not fit.
        std::vector<int> dead;
        for (auto &[fd, c] : clients_) {
            if (!c->out.flush(fd))
                dead.push_back(fd);
            else
                watch_write(*c);
        }
        for (int fd : dead)
            drop(fd);
    }
}

void ViewerServer::watch_write(Client &c) {
    struct kevent ev;
    EV_SET(&ev, c.fd, EVFILT_WRITE, c.out.empty() ? EV_DISABLE : (EV_ADD | EV_ENABLE), 0, 0, nullptr);
    kevent(kq_, &ev, 1, nullptr, 0, nullptr);
}

void ViewerServer::accept_client() {
    for (;;) {
        int fd = accept4(listen_fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0)
            return;
        xucred xu{};
        socklen_t len = sizeof xu;
        if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERCRED, &xu, &len) != 0 || xu.cr_version != XUCRED_VERSION) {
            LOGW("viewer: cannot read peer credentials; closing");
            close(fd);
            continue;
        }
        bool rw = xu.cr_uid == 0 || xu.cr_uid == geteuid(), ro = false;
        for (int g = 0; g < xu.cr_ngroups; ++g) {
            rw |= xu.cr_groups[g] == rw_gid_;
            ro |= xu.cr_groups[g] == ro_gid_;
        }
        const std::string who = user_name(xu.cr_uid);
        if (!rw && !ro) {
            LOGW("viewer: %s is in neither group %s nor %s; refused", who.c_str(), cfg_.group.c_str(),
                 cfg_.readonly_group.c_str());
            close(fd);
            continue;
        }
        auto c = std::make_unique<Client>();
        c->fd = fd;
        c->rw = rw;
        c->uid = xu.cr_uid;
        c->shm_gen.assign(cams_.size(), 0);
        struct kevent ev;
        EV_SET(&ev, fd, EVFILT_READ, EV_ADD, 0, 0, nullptr);
        kevent(kq_, &ev, 1, nullptr, 0, nullptr);
        LOGI("viewer: %s connected (%s)", who.c_str(), rw ? "full control" : "watch only");

        JsonWriter j;
        j.begin_object().kv("version", kVersion).kv("role", rw ? "rw" : "ro").key("cameras").begin_array();
        for (auto &cam : cams_)
            j.begin_object().kv("id", cam.cfg->id).kv("name", cam.cfg->name).end_object();
        j.end_array().end_object();
        c->out.push(Msg::Hello, 0, j.take());
        for (size_t i = 0; i < cams_.size(); ++i) {
            c->out.push(Msg::Zones, uint16_t(i), encode_zones(zones_.get(cams_[i].cfg->id)));
            send_shm(*c, i);
        }
        if (alerts_)
            c->out.push(Msg::Alerts, 0, encode_alerts(alerts_->active()));
        clients_[fd] = std::move(c);
    }
}

void ViewerServer::drop(int fd) {
    auto it = clients_.find(fd);
    if (it == clients_.end())
        return;
    LOGI("viewer: %s disconnected", user_name(it->second->uid).c_str());
    close(fd);
    clients_.erase(it);
}

void ViewerServer::send_shm(Client &c, size_t cam) {
    Cam &cs = cam_state_[cam];
    if (!cs.shm.valid() || c.shm_gen[cam] == cs.gen)
        return;
    int fd = cs.shm.dup_fd();
    if (fd < 0)
        return;
    c.out.push(Msg::Shm, uint16_t(cam), std::string("{}"), fd);
    c.shm_gen[cam] = cs.gen;
}

void ViewerServer::broadcast(Msg type, uint16_t cam, const std::string &payload, bool rw_only) {
    const bool droppable = type == Msg::Scene || type == Msg::Mask;
    for (auto &[fd, c] : clients_) {
        if (rw_only && !c->rw)
            continue;
        if (droppable && c->out.bytes > kMaxQueued)
            continue;  // slow viewer: skip intermediate scenes
        c->out.push(type, cam, payload);
    }
}

void ViewerServer::tick() {
    if (clients_.empty())
        return;  // nobody watching: no copies, no encoding
    for (size_t i = 0; i < cams_.size(); ++i) {
        Cam &cs = cam_state_[i];
        if (auto f = cams_[i].src->frames().take_if_newer(cs.frame_seq)) {
            const AVFrame *av = f->av;
            const int csp = colorspace_of(av);
            if (!cs.shm.matches(av->width, av->height, csp)) {
                std::string err;
                int fd = cs.shm.create(av->width, av->height, csp, err);
                if (fd < 0) {
                    LOGE("viewer: camera %s: %s", cams_[i].cfg->id.c_str(), err.c_str());
                    continue;
                }
                close(fd);
                ++cs.gen;
                for (auto &[cfd, c] : clients_)
                    send_shm(*c, i);
            }
            cs.shm.write(av);
        }
        if (auto st = cams_[i].engine->scene().take_if_newer(cs.scene_seq)) {
            broadcast(Msg::Scene, uint16_t(i), encode_scene(*st));
            if (!st->fg_mask.empty()) {
                const cv::Mat &m = st->fg_mask;
                std::string mask;
                for (auto &[fd, c] : clients_) {
                    if (!c->want_mask || c->out.bytes > kMaxQueued)
                        continue;
                    if (mask.empty()) {
                        uint32_t wh[2] = {uint32_t(m.cols), uint32_t(m.rows)};
                        mask.assign(reinterpret_cast<const char *>(wh), sizeof wh);
                        for (int y = 0; y < m.rows; ++y)
                            mask.append(m.ptr<char>(y), size_t(m.cols));
                    }
                    c->out.push(Msg::Mask, uint16_t(i), mask);
                }
            }
        }
    }
    if (uint64_t v = zones_.version(); v != zones_version_) {
        zones_version_ = v;
        for (size_t i = 0; i < cams_.size(); ++i)
            broadcast(Msg::Zones, uint16_t(i), encode_zones(zones_.get(cams_[i].cfg->id)));
    }
}

void ViewerServer::tick_slow() {
    if (clients_.empty())
        return;
    JsonWriter j;
    j.begin_array();
    for (auto &c : cams_)
        j.begin_object()
            .kv("status", c.src->status())
            .kv("fps", c.src->decode_fps(), 1)
            .kv("connected", c.src->connected())
            .end_object();
    j.end_array();
    broadcast(Msg::Status, 0, j.take());
    if (alerts_)
        broadcast(Msg::Alerts, 0, encode_alerts(alerts_->active()));
    for (size_t i = 0; i < cams_.size(); ++i) {
        Cam &cs = cam_state_[i];
        if (cs.ref_pending)
            if (int r = cams_[i].engine->take_reference_result()) {
                cs.ref_pending = false;
                broadcast(Msg::Text, uint16_t(i),
                          text_msg(r > 0 ? "Empty-room reference saved and in use" : "Saving the reference failed (see log)"),
                          true);
            }
        if (cs.uniform_pending)
            if (int r = cams_[i].engine->take_uniform_result()) {
                cs.uniform_pending = false;
                broadcast(Msg::Text, uint16_t(i),
                          text_msg(r > 0 ? "Staff uniform updated" : "Uniform update failed (see log)"), true);
            }
    }
}

void ViewerServer::handle(Client &c, const Header &h, const std::string &payload) {
    Json js(payload);
    if (Msg(h.type) == Msg::Subscribe) {
        c.want_mask = js.flag("mask");
        return;
    }
    if (Msg(h.type) != Msg::Cmd || !js.ok() || h.cam >= cams_.size())
        return;
    const size_t cam = h.cam;
    SceneEngine &eng = *cams_[cam].engine;
    const std::string cmd = js.str("cmd");

    // Available to everyone (read-only views).
    if (cmd == "heat") {
        HeatGroup g;
        HeatWindow w;
        if (!parse_heat(js.str("group"), js.str("window"), g, w))
            return;
        cv::Mat img = Heatmap::render(eng.heatmap().grid(g, w), 320, 180);
        std::string out;
        uint32_t wh[2] = {uint32_t(img.cols), uint32_t(img.rows)};
        out.assign(reinterpret_cast<const char *>(wh), sizeof wh);
        out.append(reinterpret_cast<const char *>(img.data), img.total() * 4);
        c.out.push(Msg::Heat, uint16_t(cam), out);
        return;
    }
    if (cmd == "suggest") {
        c.out.push(Msg::Suggest, uint16_t(cam), encode_polygons(eng.suggest_tables()));
        return;
    }
    if (!c.rw) {
        c.out.push(Msg::Text, uint16_t(cam), text_msg("Read-only viewer: that needs the " + cfg_.group + " group"));
        return;
    }
    const std::string who = user_name(c.uid);
    if (cmd == "reset") {
        std::string table = js.str("table");
        eng.reset_table(table);
        LOGI("viewer: %s reset table %s on camera %s", who.c_str(), table.c_str(), cams_[cam].cfg->id.c_str());
        c.out.push(Msg::Text, uint16_t(cam), text_msg("Session of " + table + " reset"));
    } else if (cmd == "reference") {
        eng.capture_reference();
        cam_state_[cam].ref_pending = true;
    } else if (cmd == "uniform") {
        eng.sample_uniform({float(js.num("x")), float(js.num("y"))});
        cam_state_[cam].uniform_pending = true;
    } else if (cmd == "clear_uniform") {
        eng.clear_uniform();
        cam_state_[cam].uniform_pending = true;
    } else if (cmd == "ack") {
        if (alerts_ && alerts_->acknowledge(uint64_t(js.num("id")), who + " (viewer)"))
            c.out.push(Msg::Text, uint16_t(cam), text_msg("Alert acknowledged"));
    } else if (cmd == "set_zones") {
        // The zones array arrives as a JSON string to keep this message flat.
        std::vector<TableZone> zones;
        if (!decode_zones(js.str("zones"), zones)) {
            c.out.push(Msg::Text, uint16_t(cam), text_msg("Bad zone data"));
            return;
        }
        zones_.set(cams_[cam].cfg->id, zones);
        std::string err;
        if (!zones_.save(err)) {
            LOGE("zones: %s", err.c_str());
            c.out.push(Msg::Text, uint16_t(cam), text_msg("Saving zones failed: " + err));
        } else {
            LOGI("viewer: %s saved %zu zone(s) for camera %s", who.c_str(), zones.size(), cams_[cam].cfg->id.c_str());
        }
    }
}

} // namespace ma::view
