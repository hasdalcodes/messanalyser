// SPDX-License-Identifier: BSD-2-Clause
#include "maintenance.h"

#include "clock.h"
#include "log.h"

#include <dirent.h>
#include <pthread_np.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <ctime>

namespace ma {

namespace {

bool is_day_name(const char *n) {
    // YYYY-MM-DD
    if (strlen(n) != 10 || n[4] != '-' || n[7] != '-')
        return false;
    for (int i : {0, 1, 2, 3, 5, 6, 8, 9})
        if (n[i] < '0' || n[i] > '9')
            return false;
    return true;
}

int remove_tree(const std::string &path) {
    int n = 0;
    DIR *d = opendir(path.c_str());
    if (!d)
        return 0;
    while (dirent *e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        std::string p = path + "/" + e->d_name;
        struct stat sb;
        if (lstat(p.c_str(), &sb) != 0)
            continue;
        if (S_ISDIR(sb.st_mode))
            n += remove_tree(p);
        else if (unlink(p.c_str()) == 0)
            ++n;
    }
    closedir(d);
    rmdir(path.c_str());
    return n;
}

} // namespace

void Maintenance::every(double period_s, std::function<void()> fn) {
    jobs_.push_back({period_s, mono_now() + period_s, std::move(fn)});
}

void Maintenance::start() {
    thread_ = std::thread([this] {
        pthread_set_name_np(pthread_self(), "ma-maint");
        while (!stop_) {
            double now = mono_now();
            for (auto &j : jobs_) {
                if (now >= j.next) {
                    j.next = now + j.period;
                    j.fn();
                }
            }
            usleep(200000);
        }
    });
}

void Maintenance::stop() {
    stop_ = true;
    if (thread_.joinable())
        thread_.join();
}

int Maintenance::prune_snapshots(const std::string &dir, int days) {
    if (days <= 0)
        return 0;
    time_t cutoff = time(nullptr) - time_t(days) * 86400;
    struct tm tm;
    char limit[16];
    strftime(limit, sizeof limit, "%Y-%m-%d", localtime_r(&cutoff, &tm));

    int removed = 0;
    DIR *cams = opendir(dir.c_str());
    if (!cams)
        return 0;
    while (dirent *c = readdir(cams)) {
        if (c->d_name[0] == '.')
            continue;
        std::string cam = dir + "/" + c->d_name;
        DIR *dd = opendir(cam.c_str());
        if (!dd)
            continue;
        std::vector<std::string> old;
        while (dirent *d = readdir(dd))
            if (is_day_name(d->d_name) && strcmp(d->d_name, limit) < 0)  // ISO dates sort as text
                old.push_back(cam + "/" + d->d_name);
        closedir(dd);
        for (auto &p : old)
            removed += remove_tree(p);
    }
    closedir(cams);
    if (removed)
        LOGI("retention: removed %d snapshot(s) older than %d days", removed, days);
    return removed;
}

} // namespace ma
