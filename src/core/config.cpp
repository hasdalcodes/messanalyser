// SPDX-License-Identifier: BSD-2-Clause
#include "config.h"

#include <syslog.h>
#include <ucl.h>

#include <algorithm>
#include <cstdint>
#include <memory>

namespace ma {

namespace {

using UclPtr = std::unique_ptr<ucl_object_t, decltype(&ucl_object_unref)>;

// Looks a dotted key up in a list of objects, first match wins.
class Lookup {
public:
    Lookup(std::initializer_list<const ucl_object_t *> objs) : objs_(objs) {}

    const ucl_object_t *find(const char *path) const {
        for (auto *o : objs_)
            if (o)
                if (auto *v = ucl_object_lookup_path(o, path))
                    return v;
        return nullptr;
    }
    void get(const char *path, std::string &v) const {
        const char *s;
        if (auto *o = find(path); o && ucl_object_tostring_safe(o, &s))
            v = s;
    }
    void get(const char *path, double &v) const {
        double d;
        if (auto *o = find(path); o && ucl_object_todouble_safe(o, &d))
            v = d;
    }
    void get(const char *path, float &v) const {
        double d = v;
        get(path, d);
        v = float(d);
    }
    void get(const char *path, int &v) const {
        int64_t i;
        if (auto *o = find(path); o && ucl_object_toint_safe(o, &i))
            v = int(i);
    }
    void get(const char *path, bool &v) const {
        bool b;
        if (auto *o = find(path); o && ucl_object_toboolean_safe(o, &b))
            v = b;
    }
    void get(const char *path, std::vector<std::string> &v) const {
        if (auto *o = find(path)) {
            v.clear();
            ucl_object_iter_t it = nullptr;
            const ucl_object_t *e;
            const char *s;
            while ((e = ucl_object_iterate(o, &it, true)))
                if (ucl_object_tostring_safe(e, &s))
                    v.push_back(s);
        }
    }
    void get(const char *path, std::vector<int> &v) const {
        if (auto *o = find(path)) {
            v.clear();
            ucl_object_iter_t it = nullptr;
            const ucl_object_t *e;
            int64_t i;
            while ((e = ucl_object_iterate(o, &it, true)))
                if (ucl_object_toint_safe(e, &i))
                    v.push_back(int(i));
        }
    }

private:
    std::vector<const ucl_object_t *> objs_;
};

int parse_level(const std::string &s) {
    if (s == "error") return LOG_ERR;
    if (s == "warning") return LOG_WARNING;
    if (s == "debug") return LOG_DEBUG;
    return LOG_INFO;
}

void read_camera(const Lookup &l, CameraConfig &c) {
    l.get("name", c.name);
    l.get("url", c.url);
    l.get("rtsp_transport", c.rtsp_transport);
    l.get("loop", c.loop);
    l.get("realtime", c.realtime);
    l.get("analysis_fps", c.analysis_fps);
    l.get("analysis_width", c.analysis_width);
    l.get("detector", c.detector);
    l.get("tracker", c.tracker);
    if (c.tracker.empty()) {
        c.tracker = default_tracker(c.detector);
        c.tracker_auto = true;
    }
    l.get("anchor", c.anchor);

    auto &s = c.session;
    l.get("session.arrive_s", s.arrive_s);
    l.get("session.leave_s", s.leave_s);
    l.get("session.cleaning_s", s.cleaning_s);
    l.get("session.count_window_s", s.count_window_s);
    l.get("session.count_drop_s", s.count_drop_s);
    l.get("session.staff_min_s", s.staff_min_s);

    auto &t = c.tracker_params;
    l.get("tracking.min_hits", t.min_hits);
    l.get("tracking.max_missed", t.max_missed);
    l.get("tracking.max_dist", t.max_dist);
    l.get("tracking.iou_threshold", t.iou_threshold);
    l.get("tracking.high_score", t.high_score);
    l.get("tracking.low_score", t.low_score);
    l.get("tracking.merge_iou", t.merge_iou);
    l.get("tracking.merge_contain", t.merge_contain);
    l.get("tracking.merge_frames", t.merge_frames);

    auto &k = c.classical;
    l.get("classical.background", k.background);
    l.get("classical.reference_image", k.reference_image);
    l.get("classical.learn_rate", k.learn_rate);
    l.get("classical.fg_learn_rate", k.fg_learn_rate);
    l.get("classical.warmup_s", k.warmup_s);
    l.get("classical.diff_threshold", k.diff_threshold);
    l.get("classical.shadow_suppression", k.shadow_suppression);
    l.get("classical.mog2_history", k.mog2_history);
    l.get("classical.mog2_var_threshold", k.mog2_var_threshold);
    l.get("classical.mog2_learn_rate", k.mog2_learn_rate);
    l.get("classical.open_px", k.open_px);
    l.get("classical.close_px", k.close_px);
    l.get("classical.person_h_top", k.person_h_top);
    l.get("classical.person_h_bottom", k.person_h_bottom);
    l.get("classical.person_aspect", k.person_aspect);
    l.get("classical.person_fill", k.person_fill);
    l.get("classical.min_area_frac", k.min_area_frac);
    l.get("classical.max_split", k.max_split);

    auto &n = c.cnn;
    l.get("cnn.model", n.model);
    l.get("cnn.input_size", n.input_size);
    l.get("cnn.score_threshold", n.score_threshold);
    l.get("cnn.nms_iou", n.nms_iou);
    l.get("cnn.containment", n.containment);
    l.get("cnn.zoom_margin", n.zoom_margin);
    l.get("cnn.zoom_up", n.zoom_up);
    l.get("cnn.threads", n.threads);

    auto &h = c.hybrid;
    l.get("hybrid.refresh_s", h.refresh_s);
    l.get("hybrid.max_cnn_fps", h.max_cnn_fps);
    l.get("hybrid.min_motion_px", h.min_motion_px);

    auto &f = c.staff;
    l.get("staff.weights.heuristic", f.w_heuristic);
    l.get("staff.weights.uniform", f.w_uniform);
    l.get("staff.weights.zone", f.w_zone);
    l.get("staff.weights.badge", f.w_badge);
    l.get("staff.on", f.on);
    l.get("staff.off", f.off);
    l.get("staff.smoothing_s", f.smoothing_s);
    l.get("staff.standing_aspect", f.standing_aspect);
    l.get("staff.moving_speed", f.moving_speed);
    l.get("staff.uniform_match", f.uniform_match);
    l.get("staff.aruco_dict", f.aruco_dict);
    l.get("staff.aruco_ids", f.aruco_ids);
    l.get("staff.aruco_fps", f.aruco_fps);
    l.get("staff.badge_hold_s", f.badge_hold_s);
    l.get("staff.uniform_file", f.uniform_file);

    auto &a = c.alerts;
    l.get("alerts.enabled", a.enabled);
    l.get("alerts.wait_first_s", a.wait_first_s);
    l.get("alerts.wait_repeat_s", a.wait_repeat_s);
    l.get("alerts.cleaning_s", a.cleaning_s);
    l.get("alerts.long_stay_s", a.long_stay_s);
    l.get("alerts.offline_s", a.offline_s);

    l.get("mjpeg.fps", c.mjpeg.fps);
    l.get("mjpeg.width", c.mjpeg.width);
    l.get("mjpeg.quality", c.mjpeg.quality);
}

bool validate(const CameraConfig &c, std::string &err) {
    auto bad = [&](const std::string &m) {
        err = "camera '" + c.id + "': " + m;
        return false;
    };
    if (c.url.empty())
        return bad("url is required");
    if (c.detector != "classical" && c.detector != "cnn" && c.detector != "hybrid")
        return bad("detector must be classical, cnn or hybrid");
    if (c.tracker != "centroid" && c.tracker != "sort" && c.tracker != "bytetrack")
        return bad("tracker must be centroid, sort or bytetrack");
    if (c.cnn.input_size < 128 || c.cnn.input_size > 1280 || c.cnn.input_size % 32)
        return bad("cnn.input_size must be a multiple of 32 in [128, 1280]");
    if (c.cnn.threads < 1 || c.cnn.threads > 64)
        return bad("cnn.threads must be in [1, 64]");
    if (c.hybrid.refresh_s <= 0 || c.hybrid.max_cnn_fps <= 0)
        return bad("hybrid.refresh_s and hybrid.max_cnn_fps must be > 0");
    if (c.staff.off > c.staff.on)
        return bad("staff.off must not exceed staff.on");
    if (c.mjpeg.fps <= 0 || c.mjpeg.fps > 30 || c.mjpeg.width < 160 || c.mjpeg.width > 3840 ||
        c.mjpeg.quality < 10 || c.mjpeg.quality > 100)
        return bad("mjpeg: fps (0, 30], width [160, 3840], quality [10, 100]");
    if (c.anchor != "seat" && c.anchor != "foot" && c.anchor != "center")
        return bad("anchor must be seat, foot or center");
    if (c.classical.background != "selective" && c.classical.background != "mog2")
        return bad("classical.background must be selective or mog2");
    if (c.analysis_fps <= 0 || c.analysis_fps > 60)
        return bad("analysis_fps must be in (0, 60]");
    if (c.analysis_width < 160 || c.analysis_width > 3840)
        return bad("analysis_width must be in [160, 3840]");
    return true;
}

} // namespace

bool load_config(const std::string &path, Config &out, std::string &err) {
    ucl_parser *parser = ucl_parser_new(UCL_PARSER_DEFAULT);
    if (!ucl_parser_add_file(parser, path.c_str())) {
        const char *e = ucl_parser_get_error(parser);
        err = path + ": " + (e ? e : "parse error");
        ucl_parser_free(parser);
        return false;
    }
    UclPtr root(ucl_parser_get_object(parser), &ucl_object_unref);
    ucl_parser_free(parser);

    Config c;
    c.path = path;
    Lookup g{root.get()};
    std::string level = "info";
    g.get("general.data_dir", c.data_dir);
    g.get("general.zones_file", c.zones_file);
    g.get("general.db_file", c.db_file);
    g.get("general.log_level", level);
    g.get("general.log_stderr", c.log_stderr);
    c.log_level = parse_level(level);
    if (c.zones_file.empty())
        c.zones_file = c.data_dir + "/zones.ucl";
    if (c.db_file.empty())
        c.db_file = c.data_dir + "/events.db";

    g.get("general.models_dir", c.models_dir);
    g.get("snapshots.enabled", c.snapshots.enabled);
    g.get("snapshots.on", c.snapshots.on);
    g.get("snapshots.blur_people", c.snapshots.blur_people);
    g.get("snapshots.jpeg_quality", c.snapshots.jpeg_quality);
    g.get("snapshots.dir", c.snapshots.dir);
    if (c.snapshots.dir.empty())
        c.snapshots.dir = c.data_dir + "/snapshots";
    c.snapshots.jpeg_quality = std::clamp(c.snapshots.jpeg_quality, 10, 100);

    g.get("web.listen", c.web.listen);
    g.get("web.tls.cert", c.web.cert);
    g.get("web.tls.key", c.web.key);
    g.get("web.tls.generate_self_signed", c.web.generate_self_signed);
    g.get("web.www_dir", c.web.www_dir);
    g.get("web.session_hours", c.web.session_hours);
    if (!c.web.listen.empty()) {
        if (c.web.listen.rfind(':') == std::string::npos) {
            err = "web.listen must be address:port (e.g. \"0.0.0.0:8443\")";
            return false;
        }
        if (c.web.generate_self_signed) {
            if (c.web.cert.empty())
                c.web.cert = c.data_dir + "/web-cert.pem";
            if (c.web.key.empty())
                c.web.key = c.data_dir + "/web-key.pem";
        }
        if (c.web.cert.empty() || c.web.key.empty()) {
            err = "web: HTTPS is required: set web.tls.cert and web.tls.key, or "
                  "web.tls.generate_self_signed = true";
            return false;
        }
    }

    g.get("viewer.socket", c.viewer.socket);
    g.get("viewer.group", c.viewer.group);
    g.get("viewer.readonly_group", c.viewer.readonly_group);

    g.get("webhook.url", c.webhook.url);
    g.get("webhook.secret", c.webhook.secret);
    g.get("webhook.timeout_s", c.webhook.timeout_s);
    g.get("webhook.retries", c.webhook.retries);
    if (!c.webhook.url.empty() && c.webhook.url.rfind("https://", 0) != 0 &&
        c.webhook.url.rfind("http://", 0) != 0) {
        err = "webhook.url must start with http:// or https://";
        return false;
    }

    g.get("retention.events_days", c.events_days);
    g.get("retention.snapshots_days", c.snapshots_days);

    g.get("ui.enabled", c.ui.enabled);
    g.get("ui.width", c.ui.width);
    g.get("ui.height", c.ui.height);
    g.get("ui.fullscreen", c.ui.fullscreen);
    g.get("ui.font", c.ui.font);
    g.get("ui.font_size", c.ui.font_size);
    g.get("ui.renderer", c.ui.renderer);
    {
        static const char *ok[] = {"auto", "opengl", "opengles2", "vulkan", "gpu", "software"};
        bool valid = false;
        for (auto *o : ok)
            valid |= c.ui.renderer == o;
        if (!valid) {
            err = "ui.renderer must be one of auto, opengl, opengles2, vulkan, gpu, software";
            return false;
        }
    }

    const ucl_object_t *defaults = ucl_object_lookup(root.get(), "defaults");
    const ucl_object_t *cams = ucl_object_lookup(root.get(), "cameras");
    if (!cams || ucl_object_type(cams) != UCL_OBJECT) {
        err = "no 'cameras { ... }' block";
        return false;
    }
    ucl_object_iter_t it = nullptr;
    const ucl_object_t *cam;
    while ((cam = ucl_object_iterate(cams, &it, true))) {
        CameraConfig cc;
        cc.id = ucl_object_key(cam);
        cc.name = cc.id;
        read_camera(Lookup{cam, defaults}, cc);
        if (Lookup{cam, defaults}.find("session.count_stable_s"))
            c.warnings.push_back("camera '" + cc.id + "': session.count_stable_s is no longer used "
                                 "(counts rise at once; drops wait session.count_drop_s)");
        if (cc.classical.reference_image.empty())
            cc.classical.reference_image = c.data_dir + "/reference-" + cc.id + ".png";
        cc.data_dir = c.data_dir;
        if (cc.staff.uniform_file.empty())
            cc.staff.uniform_file = c.data_dir + "/uniform-" + cc.id + ".yml";
        if (!validate(cc, err))
            return false;
        c.cameras.push_back(std::move(cc));
    }
    if (c.cameras.empty()) {
        err = "no cameras configured";
        return false;
    }
    std::sort(c.cameras.begin(), c.cameras.end(),
              [](const CameraConfig &a, const CameraConfig &b) { return a.id < b.id; });
    out = std::move(c);
    return true;
}

} // namespace ma
