// SPDX-License-Identifier: BSD-2-Clause
// Service side of the local viewer link: a UNIX socket served by one kqueue
// thread. Each connecting process is identified with LOCAL_PEERCRED:
//   root, the service user, or a member of viewer.group          -> full control
//   a member of viewer.readonly_group                             -> watch only
//   anyone else                                                   -> disconnected
// The socket file is mode 0660, group viewer.readonly_group, so both groups
// can connect (operators belong to both).
#pragma once

#include "../core/config.h"
#include "../scene/alerts.h"
#include "../scene/scene_engine.h"
#include "../scene/zone.h"
#include "../video/video_source.h"
#include "frame_shm.h"
#include "protocol.h"

#include <sys/types.h>

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace ma::view {

struct ViewerCamera {
    const CameraConfig *cfg;
    VideoSource *src;
    SceneEngine *engine;
};

class ViewerServer {
public:
    ViewerServer(const ViewerConfig &cfg, std::vector<ViewerCamera> cams, ZoneStore &zones, AlertManager *alerts);
    ~ViewerServer();

    bool start(std::string &err);
    void stop();

private:
    struct Client {
        int fd = -1;
        bool rw = false;
        uid_t uid = 0;
        bool want_mask = false;
        InBuffer in;
        OutQueue out;
        std::vector<uint64_t> shm_gen;   // per camera: generation of the SHM sent
    };
    struct Cam {
        ShmWriter shm;
        uint64_t gen = 0;        // bumps when the region is recreated
        uint64_t frame_seq = 0;  // last frame written
        uint64_t scene_seq = 0;
        bool ref_pending = false, uniform_pending = false;
    };

    void run();
    void warn_rw_without_ro() const;
    void accept_client();
    void drop(int fd);
    void handle(Client &c, const Header &h, const std::string &payload);
    void tick();             // frames, scenes, zones (every loop)
    void tick_slow();        // status, alerts, command results (~1 Hz)
    void send_shm(Client &c, size_t cam);
    void broadcast(Msg type, uint16_t cam, const std::string &payload, bool rw_only = false);
    void watch_write(Client &c);

    ViewerConfig cfg_;
    std::vector<ViewerCamera> cams_;
    std::vector<Cam> cam_state_;
    ZoneStore &zones_;
    AlertManager *alerts_;
    gid_t rw_gid_ = gid_t(-1), ro_gid_ = gid_t(-1);
    int listen_fd_ = -1, kq_ = -1;
    std::map<int, std::unique_ptr<Client>> clients_;
    uint64_t zones_version_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace ma::view
