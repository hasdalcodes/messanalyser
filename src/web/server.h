// SPDX-License-Identifier: BSD-2-Clause
// HTTPS / WebSocket dashboard server (libwebsockets, one service thread).
//
// HTTP:
//   POST /api/login {user, pass form-encoded}   -> session cookie
//   POST /api/logout
//   GET  /api/me | /api/cameras | /api/state | /api/events?... | /api/stats?day=YYYY-MM-DD
//   POST /api/tables/<camera>/<table>/reset     (role operator)
//   GET  /api/alerts | POST /api/alerts/<id>/ack (ack: role operator)
//   GET  /mjpeg/<camera>                        multipart/x-mixed-replace, annotated
//   GET  /snapshots/<path>                      event snapshots
//   GET  /<file>                                static files from web.www_dir
// WebSocket (wss://host/ws):
//   protocol "ma-meta": client sends "cams=a,b&tracks=1"; server pushes scene JSON
//   protocol "ma-fmp4": client sends "cam=a"; server sends {"type":"init",...},
//                       then the binary init segment and one binary fragment per frame
// All but /login.html and its assets need a valid session (cookie, SameSite=Strict).
// State-changing POSTs need a same-host Origin (browsers) or, without Origin,
// the header X-Requested-With: messanalyser (scripts).
#pragma once

#include "../core/config.h"
#include "../scene/alerts.h"
#include "../scene/scene_engine.h"
#include "../store/queries.h"
#include "../store/users.h"
#include "../video/fmp4_muxer.h"
#include "../video/video_source.h"
#include "mjpeg_encoder.h"

#include <atomic>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

struct lws;
struct lws_context;

namespace ma {

struct WebCamera {
    const CameraConfig *cfg;
    VideoSource *src;
    SceneEngine *engine;
    MjpegEncoder *mjpeg;
    Fmp4Muxer *fmp4;
};

class WebServer {
public:
    WebServer(const Config &cfg, std::vector<WebCamera> cams, AlertManager *alerts);
    ~WebServer();

    bool start(std::string &err);
    void stop();

    // libwebsockets callbacks (public for the C trampolines).
    struct Conn;
    struct Timer;
    int on_http(lws *wsi, int reason, Conn *&c, void *in, size_t len);
    int on_ws(lws *wsi, int reason, Conn *&c, void *in, size_t len, bool fmp4);
    void on_timer();

private:
    struct Session {
        std::string user;
        Role role = Role::Viewer;
        int64_t expires_ms = 0;
    };
    struct Throttle {
        int fails = 0;
        int64_t first_ms = 0, blocked_until_ms = 0;
    };

    void run();
    const Session *session_for(lws *wsi);
    std::string peer(lws *wsi);
    bool same_origin(lws *wsi);
    const WebCamera *camera(const std::string &id) const;

    // HTTP helpers
    int route(lws *wsi, Conn &c, const std::string &method, const std::string &uri);
    int handle_post(lws *wsi, Conn &c);
    int respond(lws *wsi, Conn &c, int status, const std::string &type, std::string body,
                const std::string &extra_header = {});
    int serve_file(lws *wsi, const std::string &root, const std::string &rel, bool no_cache);
    int start_mjpeg(lws *wsi, Conn &c, const std::string &cam);
    int write_mjpeg(lws *wsi, Conn &c);

    // API bodies
    std::string api_cameras();
    std::string api_state();
    std::string api_events(lws *wsi);
    std::string api_stats(lws *wsi);
    std::string api_alerts();
    int api_heatmap(lws *wsi, Conn &c, const std::string &cam);
    std::string scene_json(const WebCamera &cam, const SceneState &st, bool tracks);

    // WebSocket helpers
    int write_ws(lws *wsi, Conn &c);

    const Config &cfg_;
    std::vector<WebCamera> cams_;
    AlertManager *alerts_;
    UserStore users_;
    Queries queries_;
    lws_context *ctx_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stop_{false};

    std::map<std::string, Session> sessions_;  // token -> session (web thread only)
    std::map<std::string, Throttle> throttle_; // peer IP -> failed logins
    std::set<lws *> mjpeg_, meta_, fmp4_;      // live streaming connections
    std::string www_real_, snap_real_;         // realpath()s for containment checks
    std::unique_ptr<Timer> timer_;
};

} // namespace ma
