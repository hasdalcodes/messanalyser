// SPDX-License-Identifier: BSD-2-Clause
#include "eval.h"

#include "core/clock.h"
#include "core/event_bus.h"
#include "core/log.h"
#include "scene/scene_engine.h"
#include "scene/zone.h"
#include "store/snapshot_writer.h"
#include "video/video_source.h"
#include "vision/detector.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace ma {

namespace {

struct RefRow {
    double t;
    std::string table;
    int count;
};

bool load_reference(const std::string &path, std::vector<RefRow> &rows, std::string &err) {
    std::ifstream in(path);
    if (!in) {
        err = path + ": cannot open";
        return false;
    }
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        if (auto h = line.find('#'); h != std::string::npos)
            line.erase(h);
        line.erase(std::remove_if(line.begin(), line.end(), ::isspace), line.end());
        if (line.empty())
            continue;
        std::stringstream ss(line);
        std::string a, b, c;
        if (!std::getline(ss, a, ',') || !std::getline(ss, b, ',') || !std::getline(ss, c, ',')) {
            err = path + ":" + std::to_string(n) + ": expected time_s,table,count";
            return false;
        }
        char *end;
        double t = strtod(a.c_str(), &end);
        if (*end) {
            if (rows.empty() && a == "time_s")
                continue;  // header
            err = path + ":" + std::to_string(n) + ": bad time '" + a + "'";
            return false;
        }
        long cnt = strtol(c.c_str(), &end, 10);
        if (*end || cnt < 0) {
            err = path + ":" + std::to_string(n) + ": bad count '" + c + "'";
            return false;
        }
        rows.push_back({t, b, int(cnt)});
    }
    std::stable_sort(rows.begin(), rows.end(),
                     [](const RefRow &x, const RefRow &y) { return x.t < y.t; });
    if (rows.empty())
        err = path + ": no reference counts";
    return !rows.empty();
}

struct FormatCloser {
    void operator()(AVFormatContext *f) const { avformat_close_input(&f); }
};
struct CodecCloser {
    void operator()(AVCodecContext *c) const { avcodec_free_context(&c); }
};

struct Result {
    std::string detector;
    bool ok = false;
    std::string error;
    std::vector<int> shown, raw;  // per reference row
    int frames = 0;
    double ms_sum = 0, ms_max = 0, wall_s = 0;
};

// Plays the file once through a fresh engine with detector `det` and tracker
// `trk` (empty = the camera's). `label` names the run in the report.
Result play(const CameraConfig &cam_in, const Config &cfg, const std::string &det,
            const std::string &trk, const std::string &label,
            ZoneStore &zones, const std::vector<RefRow> &ref) {
    Result res;
    res.detector = label;
    CameraConfig cam = cam_in;
    cam.detector = det;
    if (!trk.empty())
        cam.tracker = trk;
    else if (cam.tracker_auto)
        cam.tracker = default_tracker(det);  // as if the config had this detector
    cam.loop = false;
    cam.realtime = false;

    std::string err;
    auto detector = make_detector(cam, cfg.models_dir, err);
    if (!detector) {
        res.error = err;
        return res;
    }
    AVFormatContext *raw = nullptr;
    if (int r = avformat_open_input(&raw, cam.url.c_str(), nullptr, nullptr); r < 0) {
        res.error = cam.url + ": cannot open";
        return res;
    }
    std::unique_ptr<AVFormatContext, FormatCloser> fmt(raw);
    avformat_find_stream_info(fmt.get(), nullptr);
    const AVCodec *codec = nullptr;
    int vs = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (vs < 0 || !codec) {
        res.error = cam.url + ": no video stream";
        return res;
    }
    AVStream *st = fmt->streams[vs];
    std::unique_ptr<AVCodecContext, CodecCloser> dec(avcodec_alloc_context3(codec));
    avcodec_parameters_to_context(dec.get(), st->codecpar);
    dec->thread_count = 0;
    if (avcodec_open2(dec.get(), codec, nullptr) < 0) {
        res.error = cam.url + ": cannot open decoder";
        return res;
    }
    const double tb = av_q2d(st->time_base);
    const double t0 = st->start_time != AV_NOPTS_VALUE ? st->start_time * tb : 0;

    // No sinks: events are produced (as live) and dropped.
    EventBus bus;
    bus.start();
    SnapshotConfig sc;
    sc.enabled = false;
    SnapshotWriter snaps(sc);
    VideoSource unused(cam);  // never started; the engine only holds a reference
    SceneEngine engine(cam, std::move(detector), unused, zones, bus, snaps, nullptr);

    const double period = 1.0 / std::max(0.1, cam.analysis_fps);
    double next_t = 0;
    size_t ri = 0;
    std::shared_ptr<const SceneState> last;
    uint64_t seq = 0;
    res.shown.assign(ref.size(), 0);
    res.raw.assign(ref.size(), 0);

    // Records every reference row up to media time `t` from the last state.
    auto settle = [&](double t) {
        for (; ri < ref.size() && ref[ri].t <= t; ++ri) {
            if (!last)
                continue;
            for (auto &tv : last->tables)
                if (tv.id == ref[ri].table) {
                    res.shown[ri] = tv.count;
                    res.raw[ri] = tv.raw_count;
                }
        }
    };

    const double wall0 = mono_now();
    std::unique_ptr<AVPacket, void (*)(AVPacket *)> pkt(av_packet_alloc(),
                                                       [](AVPacket *p) { av_packet_free(&p); });
    std::unique_ptr<AVFrame, void (*)(AVFrame *)> frame(av_frame_alloc(),
                                                       [](AVFrame *f) { av_frame_free(&f); });
    auto drain = [&] {
        while (avcodec_receive_frame(dec.get(), frame.get()) == 0) {
            if (frame->best_effort_timestamp == AV_NOPTS_VALUE) {
                av_frame_unref(frame.get());
                continue;
            }
            const double t = frame->best_effort_timestamp * tb - t0;
            settle(t);  // rows strictly before this frame use the previous state
            if (t + 1e-6 >= next_t) {
                next_t += period;
                if (next_t < t)
                    next_t = t + period;
                Frame f;
                f.av = av_frame_clone(frame.get());
                f.seq = ++seq;
                f.t = t;
                const double s0 = mono_now();
                engine.analyse(f);
                const double ms = (mono_now() - s0) * 1000;
                res.ms_sum += ms;
                res.ms_max = std::max(res.ms_max, ms);
                ++res.frames;
                last = engine.scene().take();
            }
            av_frame_unref(frame.get());
        }
    };
    while (av_read_frame(fmt.get(), pkt.get()) >= 0) {
        if (pkt->stream_index == vs && avcodec_send_packet(dec.get(), pkt.get()) >= 0)
            drain();
        av_packet_unref(pkt.get());
    }
    avcodec_send_packet(dec.get(), nullptr);
    drain();
    settle(1e18);
    bus.stop();
    res.wall_s = mono_now() - wall0;
    res.ok = true;
    return res;
}

struct Score {
    double mae = 0;
    int exact = 0, within1 = 0, n = 0;
    double raw_mae = 0;
};

Score score(const Result &r, const std::vector<RefRow> &ref, const std::string &table = {}) {
    Score s;
    for (size_t i = 0; i < ref.size(); ++i) {
        if (!table.empty() && ref[i].table != table)
            continue;
        int e = std::abs(r.shown[i] - ref[i].count);
        s.mae += e;
        s.raw_mae += std::abs(r.raw[i] - ref[i].count);
        s.exact += e == 0;
        s.within1 += e <= 1;
        ++s.n;
    }
    if (s.n) {
        s.mae /= s.n;
        s.raw_mae /= s.n;
    }
    return s;
}

} // namespace

int run_eval(const Config &cfg, const EvalOptions &opt) {
    const CameraConfig *cam = nullptr;
    if (opt.camera.empty()) {
        if (cfg.cameras.size() != 1) {
            fprintf(stderr, "messanalyser: --eval: %zu cameras configured; pick one with --camera\n",
                    cfg.cameras.size());
            return 64;
        }
        cam = &cfg.cameras[0];
    } else {
        for (auto &c : cfg.cameras)
            if (c.id == opt.camera)
                cam = &c;
        if (!cam) {
            fprintf(stderr, "messanalyser: --eval: no camera '%s'\n", opt.camera.c_str());
            return 64;
        }
    }
    if (cam->url.find("://") != std::string::npos) {
        fprintf(stderr, "messanalyser: --eval needs a file source; camera '%s' is %s\n",
                cam->id.c_str(), cam->url.c_str());
        return 64;
    }

    std::vector<RefRow> ref;
    std::string err;
    if (!load_reference(opt.reference, ref, err)) {
        fprintf(stderr, "messanalyser: --eval: %s\n", err.c_str());
        return 65;  // EX_DATAERR
    }
    ZoneStore zones(cfg.zones_file);
    if (!zones.load(err)) {
        fprintf(stderr, "messanalyser: zones: %s\n", err.c_str());
        return 78;
    }
    std::set<std::string> known, ref_tables;
    std::vector<std::string> zoomed;
    for (auto &z : zones.get(cam->id))
        if (z.kind == ZoneKind::Table) {
            known.insert(z.id);
            if (z.zoom)
                zoomed.push_back(z.id);
        }
    for (auto &r : ref) {
        ref_tables.insert(r.table);
        if (!known.count(r.table)) {
            fprintf(stderr, "messanalyser: --eval: table '%s' is not a table of camera '%s' in %s\n",
                    r.table.c_str(), cam->id.c_str(), cfg.zones_file.c_str());
            return 65;
        }
    }

    std::vector<std::string> dets = opt.detectors;
    if (dets.empty())
        dets.push_back(cam->detector);

    printf("eval: %s on camera %s (%s)\n", opt.reference.c_str(), cam->id.c_str(), cam->url.c_str());
    printf("      %zu reference counts, %zu table(s), %.0f-%.0f s; analysis %.1f fps at %d px",
           ref.size(), ref_tables.size(), ref.front().t, ref.back().t, cam->analysis_fps,
           cam->analysis_width);
    if (!zoomed.empty()) {
        printf("; zoom:");
        for (auto &z : zoomed)
            printf(" %s", z.c_str());
    }
    printf("\n");
    printf("      shown = the held count on screen; raw = people in the zone on that frame\n\n");

    std::vector<Result> results;
    std::vector<std::string> trks = opt.trackers;
    for (auto &t : trks)
        if (t != "centroid" && t != "sort" && t != "bytetrack") {
            fprintf(stderr, "messanalyser: --trackers: unknown tracker '%s'\n", t.c_str());
            return 64;
        }
    if (trks.empty())
        trks.push_back("");
    for (auto &d : dets)
        for (auto &t : trks) {
            std::string label = t.empty() ? d : d + "/" + t;
            fprintf(stderr, "eval: playing with %s...\n", label.c_str());
            results.push_back(play(*cam, cfg, d, t, label, zones, ref));
        }

    printf("%-18s %6s %7s %8s %8s %8s %8s %7s\n", "run", "MAE", "exact", "within1",
           "raw MAE", "ms/frm", "max ms", "frames");
    for (auto &r : results) {
        if (!r.ok) {
            printf("%-18s  failed: %s\n", r.detector.c_str(), r.error.c_str());
            continue;
        }
        Score s = score(r, ref);
        printf("%-18s %6.2f %6.0f%% %7.0f%% %8.2f %8.1f %8.1f %7d\n", r.detector.c_str(), s.mae,
               100.0 * s.exact / s.n, 100.0 * s.within1 / s.n, s.raw_mae,
               r.frames ? r.ms_sum / r.frames : 0, r.ms_max, r.frames);
    }

    printf("\nMAE per table (reference total in brackets: sum of counts / rows)\n%-18s", "run");
    for (auto &t : ref_tables) {
        int sum = 0, n = 0;
        for (auto &r : ref)
            if (r.table == t) {
                sum += r.count;
                ++n;
            }
        char h[32];
        snprintf(h, sizeof h, "%s(%.1f)", t.c_str(), n ? double(sum) / n : 0.0);
        printf(" %9s", h);
    }
    printf("\n");
    for (auto &r : results) {
        if (!r.ok)
            continue;
        printf("%-18s", r.detector.c_str());
        for (auto &t : ref_tables)
            printf(" %9.2f", score(r, ref, t).mae);
        printf("\n");
    }

    printf("\nShown count per reference time (reference / detectors)\n%-6s %-6s %4s", "time",
           "table", "ref");
    for (auto &r : results)
        if (r.ok)
            printf(" %18.18s", r.detector.c_str());
    printf("\n");
    for (size_t i = 0; i < ref.size(); ++i) {
        printf("%-6.1f %-6s %4d", ref[i].t, ref[i].table.c_str(), ref[i].count);
        for (auto &r : results)
            if (r.ok)
                printf(" %18d", r.shown[i]);
        printf("\n");
    }
    bool all_ok = std::all_of(results.begin(), results.end(), [](const Result &r) { return r.ok; });
    return all_ok ? 0 : 1;
}

} // namespace ma
