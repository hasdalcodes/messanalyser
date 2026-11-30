// SPDX-License-Identifier: BSD-2-Clause
#include "scene_engine.h"

#include "../core/clock.h"
#include "../core/log.h"

extern "C" {
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <pthread_np.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <ctime>

namespace ma {

namespace {

cv::Mat polygons_mask(const std::vector<Polygon> &polys, cv::Size sz) {
    cv::Mat mask = cv::Mat::zeros(sz, CV_8UC1);
    std::vector<std::vector<cv::Point>> pts;
    for (auto &poly : polys) {
        std::vector<cv::Point> p;
        for (auto &q : poly)
            p.emplace_back(int(std::lround(q.x * sz.width)), int(std::lround(q.y * sz.height)));
        pts.push_back(std::move(p));
    }
    if (!pts.empty())
        cv::fillPoly(mask, pts, cv::Scalar(255));
    return mask;
}

} // namespace

SceneEngine::SceneEngine(const CameraConfig &cfg, std::unique_ptr<Detector> detector,
                         const VideoSource &src, ZoneStore &zones, EventBus &bus,
                         SnapshotWriter &snapshots, AlertManager *alerts)
    : cfg_(cfg), src_(src), zones_(zones), bus_(bus), snapshots_(snapshots), alerts_(alerts),
      detector_(std::move(detector)), tracker_(make_tracker(cfg.tracker, cfg.tracker_params)),
      staff_(cfg.staff), heat_(cfg.id, cfg.data_dir + "/heatmaps"), sit_(cfg.id, cfg.data_dir + "/sitmaps") {
    anchor_ = cfg.anchor == "center" ? Anchor::Center : cfg.anchor == "foot" ? Anchor::Foot : Anchor::Seat;
    heat_.load();
    sit_.load();
    std::string err;
    if (!staff_.load_uniform(err))
        LOGW("camera %s: uniform: %s", cfg_.id.c_str(), err.c_str());
    else if (staff_.has_uniform())
        LOGI("camera %s: staff uniform loaded from %s", cfg_.id.c_str(),
             cfg_.staff.uniform_file.c_str());
}

SceneEngine::~SceneEngine() {
    stop();
    sws_freeContext(sws_);
    sws_freeContext(sws_full_);
    for (auto &[sz, c] : crop_sws_)
        sws_freeContext(c);
}

void SceneEngine::start() {
    thread_ = std::thread([this] {
        std::string name = "ma-scene-" + cfg_.id;
        pthread_set_name_np(pthread_self(), name.substr(0, 19).c_str());
        run();
    });
}

void SceneEngine::stop() {
    stop_ = true;
    if (thread_.joinable())
        thread_.join();
}

void SceneEngine::reset_table(const std::string &table_id) {
    std::lock_guard lk(cmd_mu_);
    resets_.push_back(table_id);
}

void SceneEngine::sample_uniform(Point p) {
    std::lock_guard lk(cmd_mu_);
    uniform_sample_ = p;
}

void SceneEngine::run() {
    const double period = 1.0 / cfg_.analysis_fps;
    uint64_t last_seq = 0;
    double next = mono_now();
    double fps_t0 = next;
    int fps_n = 0;
    double busy = 0;              // s spent in step() since fps_t0
    double last_slow_warn = -1e9;

    while (!stop_) {
        double now = mono_now();
        if (now < next) {
            usleep(useconds_t(std::min(next - now, 0.05) * 1e6));
            continue;
        }
        next += period;
        if (next < now)  // fell behind (slow CPU): don't try to catch up
            next = now + period;

        auto frame = src_.frames().take_if_newer(last_seq);
        if (!frame)
            continue;
        const double s0 = mono_now();
        step(*frame);
        busy += mono_now() - s0;

        ++fps_n;
        if (now - fps_t0 >= 1.0) {
            fps_ = fps_n / (now - fps_t0);
            // Analysis busy more than 90 % of the time: it cannot keep up
            // with analysis_fps (usually the CNN, more so with zoom crops).
            const double avg_ms = busy / fps_n * 1000;
            if (avg_ms > 0.9 * period * 1000 && now - last_slow_warn >= 60) {
                last_slow_warn = now;
                LOGW("camera %s: analysis takes %.0f ms per frame but analysis_fps %.1f allows "
                     "%.0f ms (%s); lower analysis_fps or cnn.input_size, use detector hybrid, "
                     "or zoom fewer tables",
                     cfg_.id.c_str(), avg_ms, cfg_.analysis_fps, period * 1000,
                     detector_->status().c_str());
            }
            fps_t0 = now;
            fps_n = 0;
            busy = 0;
        }
    }
}

void SceneEngine::sync_zones() {
    uint64_t v = zones_.version();
    if (v == zones_version_)
        return;
    zones_version_ = v;
    // Rebuild the table list, keeping running sessions of tables that still exist.
    std::vector<Table> next;
    ignore_.clear();
    staff_zones_.clear();
    table_alerts_.clear();
    masks_size_ = {};  // rebuild the masks on this frame
    for (auto &z : zones_.get(cfg_.id)) {
        if (z.kind == ZoneKind::Ignore) {
            ignore_.push_back(z.poly);
            continue;
        }
        if (z.kind == ZoneKind::Staff) {
            staff_zones_.push_back(z.poly);
            continue;
        }
        if (!z.alert_overrides.empty()) {
            AlertParams ap = cfg_.alerts;
            for (auto &[k, v] : z.alert_overrides) {
                if (k == "wait_first_s") ap.wait_first_s = v;
                else if (k == "wait_repeat_s") ap.wait_repeat_s = v;
                else if (k == "cleaning_s") ap.cleaning_s = v;
                else if (k == "long_stay_s") ap.long_stay_s = v;
            }
            table_alerts_[z.id] = ap;
        }
        SessionParams p = cfg_.session;
        p.seats = z.seats;
        if (z.arrive_s >= 0)
            p.arrive_s = z.arrive_s;
        if (z.leave_s >= 0)
            p.leave_s = z.leave_s;
        if (z.count_drop_s >= 0)
            p.count_drop_s = z.count_drop_s;
        auto it = std::find_if(tables_.begin(), tables_.end(),
                               [&](const Table &t) { return t.zone.id == z.id; });
        if (it != tables_.end()) {
            it->session.set_params(p);
            next.push_back({z, std::move(it->session)});
        } else {
            next.push_back({z, TableSession(p)});
        }
    }
    tables_ = std::move(next);
    LOGI("camera %s: %zu table(s), %zu ignore zone(s), %zu staff zone(s)", cfg_.id.c_str(),
         tables_.size(), ignore_.size(), staff_zones_.size());
}

void SceneEngine::handle_commands(double t) {
    std::lock_guard lk(cmd_mu_);
    std::vector<SessionEvent> ev;
    for (auto &id : resets_)
        for (auto &tb : tables_)
            if (tb.zone.id == id) {
                ev.clear();
                tb.session.reset(t, ev);
                for (auto &e : ev)
                    emit(id, e, "operator reset");
                bus_.post({wall_ms(), cfg_.id, id, "reset", 0, 0, "operator"});
            }
    resets_.clear();

    if (uniform_sample_) {
        std::string err;
        bool ok = staff_.sample_uniform(bgr_, *uniform_sample_, err);
        if (!ok)
            LOGE("camera %s: uniform sample: %s", cfg_.id.c_str(), err.c_str());
        else
            LOGI("camera %s: uniform colour sample added", cfg_.id.c_str());
        uniform_result_ = ok ? 1 : -1;
        uniform_sample_.reset();
    }
    if (clear_uniform_.exchange(false)) {
        staff_.clear_uniform();
        LOGI("camera %s: uniform colour cleared", cfg_.id.c_str());
        uniform_result_ = 1;
    }
}

void SceneEngine::update_reference() {
    const std::string &path = cfg_.classical.reference_image;
    if (!ref_tried_) {
        ref_tried_ = true;
        cv::Mat ref;
        if (access(path.c_str(), R_OK) == 0)  // avoid OpenCV's warning for a missing file
            ref = cv::imread(path, cv::IMREAD_COLOR);
        if (!ref.empty()) {
            if (ref.size() != bgr_.size())
                cv::resize(ref, ref, bgr_.size(), 0, 0, cv::INTER_AREA);
            detector_->set_reference(ref);
            has_reference_ = true;
            LOGI("camera %s: empty-room reference loaded from %s", cfg_.id.c_str(), path.c_str());
        }
    }
    if (capture_ref_.exchange(false)) {
        bool ok = false;
        try {
            ok = cv::imwrite(path, bgr_);
        } catch (const cv::Exception &e) {
            LOGE("camera %s: reference: %s", cfg_.id.c_str(), e.what());
        }
        if (ok) {
            detector_->set_reference(bgr_.clone());
            has_reference_ = true;
            LOGI("camera %s: empty-room reference captured to %s", cfg_.id.c_str(), path.c_str());
            bus_.post({wall_ms(), cfg_.id, "", "reference_captured", 0, 0, path});
        } else {
            LOGE("camera %s: could not write reference %s", cfg_.id.c_str(), path.c_str());
        }
        ref_result_ = ok ? 1 : -1;
    }
}

void SceneEngine::update_masks() {
    if (masks_size_ == bgr_.size())
        return;
    masks_size_ = bgr_.size();
    detector_->set_ignore_mask(ignore_.empty() ? cv::Mat() : polygons_mask(ignore_, bgr_.size()));
    std::vector<Polygon> tables;
    for (auto &t : tables_)
        tables.push_back(t.zone.poly);
    detector_->set_tables_mask(tables.empty() ? cv::Mat() : polygons_mask(tables, bgr_.size()));
    std::vector<Polygon> zoomed;
    for (auto &t : tables_)
        if (t.zone.zoom)
            zoomed.push_back(t.zone.poly);
    auto regions = zoom_regions(zoomed, cfg_.cnn.zoom_margin, cfg_.cnn.zoom_up,
                                float(bgr_.cols) / float(bgr_.rows));
    if (!regions.empty())
        LOGI("camera %s: zoom pass on %zu crop(s) for %zu table(s)", cfg_.id.c_str(),
             regions.size(), zoomed.size());
    detector_->set_zoom(std::move(regions), [this](Rect &r) { return crop_full(r); });
}

void SceneEngine::emit(const std::string &table, const SessionEvent &e, const std::string &detail) {
    Event ev;
    // SessionEvent times are monotonic; convert to wall clock.
    ev.ts_ms = wall_ms() - int64_t((mono_now() - e.t) * 1000);
    ev.camera = cfg_.id;
    ev.table = table;
    ev.type = std::string(to_string(e.type));
    ev.count = e.count;
    ev.value = e.value;
    ev.detail = detail;
    bus_.post(std::move(ev));
}

void SceneEngine::write_snapshots(const Frame &frame, const std::vector<PendingSnapshot> &pending,
                                  const std::vector<Track> &tracks) {
    // Full-resolution BGR, only when an event actually needs a snapshot.
    const AVFrame *f = frame.av;
    sws_full_ = sws_getCachedContext(sws_full_, f->width, f->height, AVPixelFormat(f->format),
                                     f->width, f->height, AV_PIX_FMT_BGR24, SWS_BILINEAR, nullptr,
                                     nullptr, nullptr);
    cv::Mat img(f->height, f->width, CV_8UC3);
    uint8_t *dst[1] = {img.data};
    int stride[1] = {int(img.step)};
    sws_scale(sws_full_, f->data, f->linesize, 0, f->height, dst, stride);

    const float kx = float(f->width) / bgr_.cols, ky = float(f->height) / bgr_.rows;
    if (snapshots_.blur_people()) {
        for (const auto &tk : tracks) {
            if (!tk.confirmed || tk.missed > 0)
                continue;
            cv::Rect r = cv::Rect(int(tk.box.x * kx), int(tk.box.y * ky), int(tk.box.w * kx),
                                  int(tk.box.h * ky)) &
                         cv::Rect(0, 0, img.cols, img.rows);
            if (r.area() > 0) {
                int k = std::max(3, (std::min(r.width, r.height) / 4) | 1);
                cv::GaussianBlur(img(r), img(r), {k, k}, 0);
            }
        }
    }
    const double thick = std::max(2.0, img.cols / 640.0 * 2);
    const double font = std::max(0.5, img.cols / 1280.0);
    char when[32];
    time_t now = time(nullptr);
    struct tm tm;
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", localtime_r(&now, &tm));

    for (const auto &ps : pending) {
        cv::Mat out = pending.size() > 1 ? img.clone() : img;
        const auto &tb = tables_[ps.table];
        std::vector<cv::Point> pts;
        for (auto &p : tb.zone.poly)
            pts.emplace_back(int(p.x * img.cols), int(p.y * img.rows));
        cv::polylines(out, pts, true, {0, 255, 255}, int(thick));
        // Hershey fonts are ASCII-only; labels are built with " - ".
        std::string label = ps.label + " - " + when;
        int base = 0;
        cv::Size ts = cv::getTextSize(label, cv::FONT_HERSHEY_SIMPLEX, font, 1, &base);
        cv::rectangle(out, {8, 8}, {16 + ts.width, 16 + ts.height + base}, {0, 0, 0}, cv::FILLED);
        cv::putText(out, label, {12, 12 + ts.height}, cv::FONT_HERSHEY_SIMPLEX, font,
                    {255, 255, 255}, 1, cv::LINE_AA);
        snapshots_.submit(out, ps.path);
    }
}

cv::Mat SceneEngine::crop_full(Rect &n) {
    const AVFrame *f = cur_av_;
    if (!f)
        return {};
    const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(AVPixelFormat(f->format));
    if (!d || (d->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BITSTREAM | AV_PIX_FMT_FLAG_PAL)))
        return {};
    // Align the crop to the chroma subsampling so every plane starts on a sample.
    const int ax = 1 << d->log2_chroma_w, ay = 1 << d->log2_chroma_h;
    const int x = std::clamp(int(n.x * f->width), 0, f->width) / ax * ax;
    const int y = std::clamp(int(n.y * f->height), 0, f->height) / ay * ay;
    const int x1 = std::min(f->width, int(std::ceil((n.x + n.w) * f->width)));
    const int y1 = std::min(f->height, int(std::ceil((n.y + n.h) * f->height)));
    const int w = (x1 - x) / ax * ax, h = (y1 - y) / ay * ay;
    if (w < 16 || h < 16)
        return {};

    // Each plane's start: shifted by the subsampling for chroma planes and by
    // the component step (bytes per pixel) for packed / interleaved planes.
    const uint8_t *src[4] = {};
    bool seen[4] = {};
    for (int c = 0; c < d->nb_components; ++c) {
        const auto &comp = d->comp[c];
        if (seen[comp.plane])
            continue;
        seen[comp.plane] = true;
        const bool chroma = (c == 1 || c == 2) && !(d->flags & AV_PIX_FMT_FLAG_RGB);
        const int hs = chroma ? d->log2_chroma_w : 0, vs = chroma ? d->log2_chroma_h : 0;
        src[comp.plane] = f->data[comp.plane] + (y >> vs) * f->linesize[comp.plane] +
                          (x >> hs) * comp.step;
    }
    SwsContext *&sws = crop_sws_[{w, h}];
    sws = sws_getCachedContext(sws, w, h, AVPixelFormat(f->format), w, h, AV_PIX_FMT_BGR24,
                               SWS_POINT, nullptr, nullptr, nullptr);
    if (!sws)
        return {};
    cv::Mat img(h, w, CV_8UC3);
    uint8_t *dst[1] = {img.data};
    int stride[1] = {int(img.step)};
    sws_scale(sws, src, f->linesize, 0, h, dst, stride);
    n = {float(x) / f->width, float(y) / f->height, float(w) / f->width, float(h) / f->height};
    return img;
}

void SceneEngine::step(const Frame &frame) {
    const double t0 = mono_now();
    const AVFrame *f = frame.av;

    // Downscale + YUV->BGR in one swscale pass.
    const int aw = std::min(cfg_.analysis_width, f->width);
    const int ah = std::max(2, int(std::lround(double(f->height) * aw / f->width)) & ~1);
    sws_ = sws_getCachedContext(sws_, f->width, f->height, AVPixelFormat(f->format), aw, ah,
                                AV_PIX_FMT_BGR24, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    bgr_.create(ah, aw, CV_8UC3);
    uint8_t *dst[1] = {bgr_.data};
    int dst_stride[1] = {int(bgr_.step)};
    sws_scale(sws_, f->data, f->linesize, 0, f->height, dst, dst_stride);

    sync_zones();
    update_reference();
    update_masks();
    handle_commands(frame.t);

    cur_av_ = f;
    auto dets = detector_->detect(bgr_, frame.t);
    cur_av_ = nullptr;
    const bool observed = dets.has_value();
    if (observed && !ignore_.empty()) {
        // Drop detections centred in an ignore zone (any detector type).
        std::erase_if(*dets, [&](const Detection &d) {
            Point c = d.box.center();
            c.x /= aw;
            c.y /= ah;
            for (auto &poly : ignore_)
                if (point_in_polygon(poly, c))
                    return true;
            return false;
        });
    }
    // Hybrid between CNN runs: keep the tracks as they are.
    const auto &tracks = observed ? tracker_->update(*dets, frame.t) : tracker_->tracks();

    // Full-resolution luma (zero-copy view of the Y plane) for the badge search.
    cv::Mat gray_full(f->height, f->width, CV_8UC1, f->data[0], size_t(f->linesize[0]));
    if (observed)
        staff_.update(frame.t, tracks, bgr_, gray_full, staff_zones_, anchor_);

    auto st = std::make_shared<SceneState>();
    st->camera = cfg_.id;
    st->t = frame.t;
    st->detector = detector_->status();
    st->tracker = std::string(tracker_->name());
    st->analysis_fps = fps_;
    st->fg_mask = detector_->debug_mask();
    st->ignore = ignore_;
    st->staff_zones = staff_zones_;
    st->reference = has_reference_;
    st->uniform = staff_.has_uniform();

    // Assign confirmed tracks to tables by their anchor point.
    const float sx = 1.f / aw, sy = 1.f / ah;
    std::vector<int> guests(tables_.size(), 0);
    std::vector<char> staff(tables_.size(), 0);
    for (const auto &tk : tracks) {
        if (tk.missed > 0)
            continue;  // not seen in the last observation
        TrackView v;
        v.id = tk.id;
        v.box = {tk.box.x * sx, tk.box.y * sy, tk.box.w * sx, tk.box.h * sy};
        // Between CNN runs boxes are frozen; don't let the overlay extrapolate them.
        v.vel = observed ? Point{tk.velocity.x * sx, tk.velocity.y * sy} : Point{};
        v.staff = staff_.is_staff(tk.id);
        v.staff_score = staff_.score(tk.id);
        v.confirmed = tk.confirmed;
        if (tk.confirmed) {
            ++st->people;
            st->staff += v.staff;
            Point a = anchor_point(v.box, anchor_);
            for (size_t i = 0; i < tables_.size(); ++i) {
                if (point_in_polygon(tables_[i].zone.poly, a)) {
                    v.table = tables_[i].zone.id;
                    if (v.staff)
                        staff[i] = 1;
                    else
                        ++guests[i];
                    break;
                }
            }
        }
        st->tracks.push_back(std::move(v));
    }

    // Heatmap (everyone) and sitting-position learning (guests).
    {
        const double dt = last_step_t_ < 0 ? 0 : std::clamp(frame.t - last_step_t_, 0.0, 1.0);
        last_step_t_ = frame.t;
        std::vector<SitObservation> sits;
        for (const auto &v : st->tracks) {
            if (!v.confirmed)
                continue;
            Point a = anchor_point(v.box, anchor_);
            heat_.add(a, v.staff, dt);
            if (!v.staff)
                sits.push_back({v.id, a, v.box.h});
        }
        sit_.observe(sits, frame.t);
    }


    std::vector<SessionEvent> ev;
    std::vector<PendingSnapshot> shots;
    for (size_t i = 0; i < tables_.size(); ++i) {
        auto &t = tables_[i];
        ev.clear();
        t.session.update(frame.t, guests[i], staff[i], ev);
        for (auto &e : ev) {
            std::string type(to_string(e.type)), detail;
            if (snapshots_.wants(type)) {
                int64_t ts = wall_ms() - int64_t((mono_now() - e.t) * 1000);
                std::string path = snapshots_.path_for(cfg_.id, t.zone.id, type, ts);
                shots.push_back({i, t.zone.name + " " + type + " - " + std::to_string(e.count) + " ppl", path});
                detail = "snapshot=" + path;
            }
            if (e.type == SessionEventType::StaffVisit && e.first)
                detail = "first";
            emit(t.zone.id, e, detail);
            LOGI("camera %s table %s: %s (count %d, %.0f s)", cfg_.id.c_str(), t.zone.id.c_str(),
                 type.c_str(), e.count, e.value);
        }
        TableView tv;
        tv.id = t.zone.id;
        tv.name = t.zone.name;
        tv.poly = t.zone.poly;
        tv.state = t.session.state();
        tv.count = t.session.stable_count();
        tv.raw_count = guests[i];
        tv.seats = t.zone.seats;
        tv.over_seats = t.session.over_seats();
        tv.dropping = t.session.dropping_to();
        tv.zoom = t.zone.zoom;
        tv.dwell = t.session.dwell(frame.t);
        tv.since_staff = t.session.since_staff(frame.t);
        tv.staff_visited = t.session.staff_visited();
        tv.cleaning_for = t.session.cleaning_for(frame.t);
        if (t.session.has_session())
            ++st->occupied;
        st->tables.push_back(std::move(tv));
    }

    // Alert rules; a snapshot is taken for each newly raised table alert.
    if (alerts_) {
        alerts_->update_tables(cfg_, st->tables, table_alerts_, [&](const Alert &a) -> std::string {
            if (!snapshots_.wants("alert"))
                return {};
            for (size_t i = 0; i < tables_.size(); ++i)
                if (tables_[i].zone.id == a.table) {
                    std::string path = snapshots_.path_for(cfg_.id, a.table, std::string("alert-") + to_string(a.type), a.raised_ms);
                    std::string label = std::string("ALERT ") + to_string(a.type) + ": " + a.message;
                    for (char &ch : label)
                        if (static_cast<unsigned char>(ch) >= 0x80) ch = '?';
                    shots.push_back({i, label, path});
                    return path;
                }
            return {};
        });
    }
    if (!shots.empty())
        write_snapshots(frame, shots, tracks);

    // Occupancy sample for the stats page (occupied tables / all tables).
    if (!tables_.empty() && frame.t - last_occupancy_t_ >= kOccupancySampleS) {
        last_occupancy_t_ = frame.t;
        bus_.post({wall_ms(), cfg_.id, "", "occupancy", st->occupied, double(tables_.size()), ""});
    }

    st->analysis_ms = (mono_now() - t0) * 1000;

    // Periodic debug summary (for tuning detectors): every ~5 s.
    if (frame.t - last_stats_t_ >= 5.0) {
        last_stats_t_ = frame.t;
        LOGD("camera %s stats: %s, detections %s, people %d (staff %d), occupied %d/%zu, %.1f ms",
             cfg_.id.c_str(), st->detector.c_str(),
             observed ? std::to_string(dets->size()).c_str() : "-", st->people, st->staff,
             st->occupied, tables_.size(), st->analysis_ms);
    }
    scene_.publish(std::move(st));
}

} // namespace ma

namespace ma {

std::vector<Polygon> SceneEngine::suggest_tables() const {
    cv::Mat ref;
    const std::string &path = cfg_.classical.reference_image;
    if (access(path.c_str(), R_OK) == 0)
        ref = cv::imread(path, cv::IMREAD_COLOR);
    return sit_.suggest(ref, zones_.get(cfg_.id));
}

void SceneEngine::save_learning() {
    std::string err;
    if (!heat_.save(err))
        LOGW("camera %s: heatmap: %s", cfg_.id.c_str(), err.c_str());
    if (!sit_.save(err))
        LOGW("camera %s: sit learning: %s", cfg_.id.c_str(), err.c_str());
}

} // namespace ma
