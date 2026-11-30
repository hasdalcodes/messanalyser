// SPDX-License-Identifier: BSD-2-Clause
// messanalyser: live restaurant table analytics.
#include "core/clock.h"
#include "core/config.h"
#include "core/event_bus.h"
#include "core/fsutil.h"
#include "core/log.h"
#include "core/maintenance.h"
#include "eval.h"
#include "scene/alerts.h"
#include "store/webhook.h"
#include "scene/scene_engine.h"
#include "scene/zone.h"
#include "store/snapshot_writer.h"
#include "store/sqlite_store.h"
#include "store/users.h"
#include "ui/app.h"
#include "ui/local_backend.h"
#include "video/fmp4_muxer.h"
#include "video/video_source.h"
#include "web/mjpeg_encoder.h"
#include "web/server.h"
#include "web/tls_cert.h"
#include "viewer/viewer_server.h"

extern "C" {
#include <libavutil/log.h>
}

#include <getopt.h>
#include <readpassphrase.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <memory>
#include <string>

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop = true; }

void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [-v] [-n] [-c config] [--shot file.png] [--shot-after s] [--exit-after s]\n"
            "       %s [-c config] --add-user NAME [--role viewer|operator]\n"
            "       %s [-c config] --passwd NAME | --del-user NAME | --set-role NAME --role ROLE\n"
            "       %s [-c config] --list-users | --check-config\n"
            "       %s [-c config] --eval reference.csv [--camera ID] [--detectors a,b] [--trackers a,b]\n"
            "  -c, --config FILE    configuration (default /usr/local/etc/messanalyser.conf)\n"
            "  -n, --headless       no window (analysis, logging and web only)\n"
            "  -v, --verbose        debug logging to stderr\n"
            "      --shot FILE      save a screenshot of the window...\n"
            "      --shot-after S   ...S seconds after start (default 10)\n"
            "      --exit-after S   quit after S seconds\n"
            "      --eval CSV       accuracy benchmark: play the camera's file as fast as possible\n"
            "                       and compare table counts with CSV (time_s,table,count)\n"
            "      --camera ID      camera to evaluate (needed with several cameras)\n"
            "      --detectors LIST compare detectors, e.g. classical,cnn,hybrid (default: config's)\n"
            "      --trackers LIST  compare trackers, e.g. centroid,sort,bytetrack (default: config's)\n"
            "Web users: passwords are read from the terminal (or one line from stdin).\n",
            prog, prog, prog, prog, prog);
}

// Reads a new password: twice from the terminal, or one line from stdin.
bool read_new_password(std::string &out) {
    if (!isatty(STDIN_FILENO)) {
        if (!std::getline(std::cin, out))
            return false;
        return true;
    }
    char a[256], b[256];
    if (!readpassphrase("New password: ", a, sizeof a, RPP_REQUIRE_TTY) ||
        !readpassphrase("Repeat password: ", b, sizeof b, RPP_REQUIRE_TTY))
        return false;
    bool same = strcmp(a, b) == 0;
    out = a;
    explicit_bzero(a, sizeof a);
    explicit_bzero(b, sizeof b);
    if (!same)
        fprintf(stderr, "messanalyser: passwords do not match\n");
    return same;
}

int user_command(const ma::Config &cfg, const std::string &cmd, const std::string &name,
                 const std::string &role_s) {
    if (!ma::mkdirs(cfg.data_dir)) {
        fprintf(stderr, "messanalyser: %s: %s\n", cfg.data_dir.c_str(), strerror(errno));
        return 73;
    }
    ma::UserStore users;
    std::string err;
    if (!users.open(cfg.db_file, err)) {
        fprintf(stderr, "messanalyser: %s\n", err.c_str());
        return 73;
    }
    auto role = ma::parse_role(role_s.empty() ? "viewer" : role_s);
    if (!role) {
        fprintf(stderr, "messanalyser: --role must be viewer or operator\n");
        return 64;
    }
    bool ok = true;
    if (cmd == "list") {
        for (auto &u : users.list(err)) {
            time_t t = time_t(u.created_ms / 1000);
            char d[32];
            strftime(d, sizeof d, "%Y-%m-%d %H:%M", localtime(&t));
            printf("%-24s %-9s created %s\n", u.name.c_str(), ma::to_string(u.role).c_str(), d);
        }
        ok = err.empty();
    } else if (cmd == "add" || cmd == "passwd") {
        std::string pw;
        if (!read_new_password(pw))
            return 1;
        ok = cmd == "add" ? users.add(name, pw, *role, err) : users.set_password(name, pw, err);
        explicit_bzero(pw.data(), pw.size());
        if (ok)
            printf("%s: %s\n", name.c_str(), cmd == "add" ? ("added as " + ma::to_string(*role)).c_str()
                                                         : "password changed");
    } else if (cmd == "del") {
        ok = users.remove(name, err);
        if (ok)
            printf("%s: removed\n", name.c_str());
    } else if (cmd == "role") {
        ok = users.set_role(name, *role, err);
        if (ok)
            printf("%s: now %s\n", name.c_str(), ma::to_string(*role).c_str());
    }
    if (!ok)
        fprintf(stderr, "messanalyser: %s\n", err.c_str());
    return ok ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
    std::string config_path = "/usr/local/etc/messanalyser.conf";
    bool verbose = false, headless = false;
    std::string user_cmd, user_name, user_role;
    ma::ui::RunOptions ropt;
    ma::EvalOptions eval;
    ropt.shot_after = 10;

    static const option longopts[] = {
        {"config", required_argument, nullptr, 'c'},
        {"headless", no_argument, nullptr, 'n'},
        {"verbose", no_argument, nullptr, 'v'},
        {"shot", required_argument, nullptr, 1},
        {"shot-after", required_argument, nullptr, 2},
        {"exit-after", required_argument, nullptr, 3},
        {"script", required_argument, nullptr, 4},
        {"check-config", no_argument, nullptr, 16},
        {"add-user", required_argument, nullptr, 10},
        {"del-user", required_argument, nullptr, 11},
        {"passwd", required_argument, nullptr, 12},
        {"set-role", required_argument, nullptr, 13},
        {"list-users", no_argument, nullptr, 14},
        {"role", required_argument, nullptr, 15},
        {"eval", required_argument, nullptr, 20},
        {"camera", required_argument, nullptr, 21},
        {"detectors", required_argument, nullptr, 22},
        {"trackers", required_argument, nullptr, 23},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0},
    };
    int ch;
    while ((ch = getopt_long(argc, argv, "c:nvh", longopts, nullptr)) != -1) {
        switch (ch) {
        case 'c': config_path = optarg; break;
        case 'n': headless = true; break;
        case 'v': verbose = true; break;
        case 1: ropt.shot_path = optarg; break;
        case 2: ropt.shot_after = atof(optarg); break;
        case 3: ropt.exit_after = atof(optarg); break;
        case 4: ropt.script = optarg; break;
        case 10: user_cmd = "add"; user_name = optarg; break;
        case 11: user_cmd = "del"; user_name = optarg; break;
        case 12: user_cmd = "passwd"; user_name = optarg; break;
        case 13: user_cmd = "role"; user_name = optarg; break;
        case 14: user_cmd = "list"; break;
        case 15: user_role = optarg; break;
        case 16: user_cmd = "check"; break;
        case 20: eval.reference = optarg; break;
        case 21: eval.camera = optarg; break;
        case 22:
        case 23: {
            auto &list = ch == 22 ? eval.detectors : eval.trackers;
            std::string s = optarg;
            for (size_t p = 0; p <= s.size();) {
                size_t c = s.find(',', p);
                if (c == std::string::npos)
                    c = s.size();
                if (c > p)
                    list.push_back(s.substr(p, c - p));
                p = c + 1;
            }
            break;
        }
        default: usage(argv[0]); return ch == 'h' ? 0 : 64;
        }
    }

    ma::Config cfg;
    std::string err;
    if (!ma::load_config(config_path, cfg, err)) {
        fprintf(stderr, "messanalyser: config: %s\n", err.c_str());
        return 78;  // EX_CONFIG
    }
    if (user_cmd == "check") {
        for (auto &w : cfg.warnings)
            fprintf(stderr, "warning: %s\n", w.c_str());
        printf("%s: OK (%zu camera(s))\n", config_path.c_str(), cfg.cameras.size());
        return 0;
    }
    if (!user_cmd.empty())
        return user_command(cfg, user_cmd, user_name, user_role);
    if (!eval.reference.empty()) {
        ma::log::init("messanalyser", true, verbose ? LOG_DEBUG : LOG_WARNING);
        av_log_set_level(AV_LOG_ERROR);
        return ma::run_eval(cfg, eval);
    }

    ma::log::init("messanalyser", verbose || cfg.log_stderr, verbose ? LOG_DEBUG : cfg.log_level);
    av_log_set_level(verbose ? AV_LOG_WARNING : AV_LOG_ERROR);
    for (auto &w : cfg.warnings)
        LOGW("config: %s", w.c_str());
    if (!cfg.ui.enabled)
        headless = true;

    if (!ma::mkdirs(cfg.data_dir)) {
        LOGE("data dir %s: %s", cfg.data_dir.c_str(), strerror(errno));
        return 73;  // EX_CANTCREAT
    }

    ma::ZoneStore zones(cfg.zones_file);
    if (!zones.load(err)) {
        LOGE("zones: %s", err.c_str());
        return 78;
    }

    ma::SqliteStore db;
    if (!db.open(cfg.db_file, err)) {
        LOGE("database: %s", err.c_str());
        return 73;
    }
    if (int n = db.prune(cfg.events_days); n > 0)
        LOGI("pruned %d event(s) older than %d days", n, cfg.events_days);
    db.set_retention(cfg.events_days);

    // Web prerequisites: certificate (generated if asked to and missing).
    const bool web = !cfg.web.listen.empty();
    if (web && cfg.web.generate_self_signed && access(cfg.web.cert.c_str(), R_OK) != 0 &&
        access(cfg.web.key.c_str(), R_OK) != 0) {
        std::string host = cfg.web.listen.substr(0, cfg.web.listen.rfind(':'));
        if (!ma::generate_self_signed(cfg.web.cert, cfg.web.key, {host}, err)) {
            LOGE("web: %s", err.c_str());
            return 73;
        }
        LOGI("web: generated self-signed certificate %s", cfg.web.cert.c_str());
    }

    ma::EventBus bus;
    bus.add_sink(&db);
    bus.start();
    bus.post({ma::wall_ms(), "", "", "startup", 0, 0, config_path});

    ma::WebhookSender webhook(cfg.webhook);
    webhook.start();
    ma::AlertManager alerts(bus, cfg.webhook.url.empty() ? nullptr : &webhook);

    ma::SnapshotWriter snapshots(cfg.snapshots);
    snapshots.start();
    ma::mkdirs(cfg.snapshots.dir);

    // Create all detectors first so a missing model fails at startup.
    std::vector<std::unique_ptr<ma::Detector>> detectors;
    for (const auto &cam : cfg.cameras) {
        auto d = ma::make_detector(cam, cfg.models_dir, err);
        if (!d) {
            LOGE("camera %s: detector '%s': %s", cam.id.c_str(), cam.detector.c_str(), err.c_str());
            snapshots.stop();
            bus.stop();
            return 78;
        }
        detectors.push_back(std::move(d));
    }

    std::vector<std::unique_ptr<ma::VideoSource>> sources;
    std::vector<std::unique_ptr<ma::SceneEngine>> engines;
    std::vector<std::unique_ptr<ma::Fmp4Muxer>> muxers;
    std::vector<std::unique_ptr<ma::MjpegEncoder>> mjpegs;
    std::vector<ma::ui::LocalCamera> handles;
    std::vector<ma::WebCamera> web_cams;
    for (size_t i = 0; i < cfg.cameras.size(); ++i) {
        const auto &cam = cfg.cameras[i];
        sources.push_back(std::make_unique<ma::VideoSource>(cam));
        engines.push_back(std::make_unique<ma::SceneEngine>(cam, std::move(detectors[i]),
                                                            *sources.back(), zones, bus, snapshots, &alerts));
        handles.push_back({&cam, sources.back().get(), engines.back().get()});
        if (web) {
            muxers.push_back(std::make_unique<ma::Fmp4Muxer>());
            sources.back()->set_packet_observer(muxers.back().get());
            mjpegs.push_back(std::make_unique<ma::MjpegEncoder>(cam, *sources.back(), *engines.back()));
            web_cams.push_back({&cam, sources.back().get(), engines.back().get(),
                                mjpegs.back().get(), muxers.back().get()});
        }
    }
    for (auto &s : sources)
        s->start();
    for (auto &e : engines)
        e->start();
    for (auto &m : mjpegs)
        m->start();

    // Housekeeping: camera-offline alerts, snapshot retention.
    ma::Maintenance maint;
    maint.every(1.0, [&] {
        for (size_t i = 0; i < cfg.cameras.size(); ++i)
            alerts.update_camera(cfg.cameras[i], sources[i]->connected(), ma::mono_now());
    });
    maint.every(3600.0, [&] { ma::Maintenance::prune_snapshots(cfg.snapshots.dir, cfg.snapshots_days); });
    maint.every(300.0, [&] {
        for (auto &e : engines)
            e->save_learning();  // heatmaps + sitting-position learning
    });
    ma::Maintenance::prune_snapshots(cfg.snapshots.dir, cfg.snapshots_days);
    maint.start();

    std::unique_ptr<ma::WebServer> server;
    if (web) {
        server = std::make_unique<ma::WebServer>(cfg, web_cams, &alerts);
        if (!server->start(err)) {
            LOGE("web: %s", err.c_str());
            server.reset();
        }
    }
    // Local viewer socket (messanalyser-view), if configured.
    std::unique_ptr<ma::view::ViewerServer> viewer;
    if (!cfg.viewer.socket.empty()) {
        std::vector<ma::view::ViewerCamera> vcams;
        for (size_t i = 0; i < cfg.cameras.size(); ++i)
            vcams.push_back({&cfg.cameras[i], sources[i].get(), engines[i].get()});
        viewer = std::make_unique<ma::view::ViewerServer>(cfg.viewer, vcams, zones, &alerts);
        if (!viewer->start(err)) {
            LOGE("viewer: %s", err.c_str());
            viewer.reset();
        }
    }

    LOGI("started: %zu camera(s), data in %s", cfg.cameras.size(), cfg.data_dir.c_str());

    signal(SIGPIPE, SIG_IGN);
    int rc = 0;
    if (headless) {
        signal(SIGINT, on_signal);
        signal(SIGTERM, on_signal);
        const double start = ma::mono_now();
        while (!g_stop && (ropt.exit_after <= 0 || ma::mono_now() - start < ropt.exit_after))
            usleep(200000);
    } else {
        ma::ui::LocalBackend local(handles, zones, &alerts);
        ma::ui::App app(cfg.ui, local, cfg.data_dir);
        if (!app.init(err)) {
            LOGE("ui: %s (use -n for headless mode)", err.c_str());
            rc = 69;  // EX_UNAVAILABLE
        } else {
            app.run(g_stop, ropt);
        }
    }

    LOGI("shutting down");
    maint.stop();
    if (viewer)
        viewer->stop();
    if (server)
        server->stop();
    for (auto &m : mjpegs)
        m->stop();
    for (auto &e : engines)
        e->stop();
    for (auto &e : engines)
        e->save_learning();
    for (auto &s : sources)
        s->stop();
    bus.post({ma::wall_ms(), "", "", "shutdown", 0, 0, ""});
    snapshots.stop();
    webhook.stop();
    bus.stop();
    ma::log::shutdown();
    return rc;
}
