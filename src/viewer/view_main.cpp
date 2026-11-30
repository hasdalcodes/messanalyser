// SPDX-License-Identifier: BSD-2-Clause
// messanalyser-view: the local window for a running messanalyser service.
// Connects to the service's UNIX socket; video comes through shared memory.
#include "../core/clock.h"
#include "../core/log.h"
#include "../ui/app.h"
#include "remote_backend.h"

#include <getopt.h>
#include <pwd.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [-s socket] [-f font] [-z size] [-W width] [-H height] [--fullscreen]\n"
            "          [--renderer auto|opengl|vulkan|software] [-v]\n"
            "  -s, --socket PATH   service socket (default /var/run/messanalyser/view.sock)\n"
            "  -f, --font FILE     TTF font (default DejaVuSans)\n"
            "  Screenshots (F12) go to the current directory.\n",
            prog);
}

} // namespace

int main(int argc, char **argv) {
    std::string socket_path = "/var/run/messanalyser/view.sock";
    ma::UiConfig ui;
    ma::ui::RunOptions ropt;
    ropt.shot_after = 10;
    bool verbose = false;

    static const option longopts[] = {
        {"socket", required_argument, nullptr, 's'},
        {"font", required_argument, nullptr, 'f'},
        {"font-size", required_argument, nullptr, 'z'},
        {"width", required_argument, nullptr, 'W'},
        {"height", required_argument, nullptr, 'H'},
        {"fullscreen", no_argument, nullptr, 1},
        {"renderer", required_argument, nullptr, 2},
        {"shot", required_argument, nullptr, 3},
        {"shot-after", required_argument, nullptr, 4},
        {"exit-after", required_argument, nullptr, 5},
        {"script", required_argument, nullptr, 6},
        {"verbose", no_argument, nullptr, 'v'},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0},
    };
    int ch;
    while ((ch = getopt_long(argc, argv, "s:f:z:W:H:vh", longopts, nullptr)) != -1) {
        switch (ch) {
        case 's': socket_path = optarg; break;
        case 'f': ui.font = optarg; break;
        case 'z': ui.font_size = float(atof(optarg)); break;
        case 'W': ui.width = atoi(optarg); break;
        case 'H': ui.height = atoi(optarg); break;
        case 'v': verbose = true; break;
        case 1: ui.fullscreen = true; break;
        case 2: ui.renderer = optarg; break;
        case 3: ropt.shot_path = optarg; break;
        case 4: ropt.shot_after = atof(optarg); break;
        case 5: ropt.exit_after = atof(optarg); break;
        case 6: ropt.script = optarg; break;
        default: usage(argv[0]); return ch == 'h' ? 0 : 64;
        }
    }
    ma::log::init("messanalyser-view", true, verbose ? LOG_DEBUG : LOG_INFO);

    ma::view::RemoteBackend backend;
    std::string err;
    if (!backend.connect(socket_path, 5.0, err)) {
        fprintf(stderr, "messanalyser-view: %s\n", err.c_str());
        return 69;  // EX_UNAVAILABLE
    }
    char cwd[1024];
    std::string shots = getcwd(cwd, sizeof cwd) ? cwd : ".";
    ma::ui::App app(ui, backend, shots);
    if (!app.init(err)) {
        fprintf(stderr, "messanalyser-view: %s\n", err.c_str());
        return 69;
    }
    std::atomic<bool> stop{false};
    app.run(stop, ropt);
    return backend.alive() ? 0 : 75;  // EX_TEMPFAIL: lost the service
}
