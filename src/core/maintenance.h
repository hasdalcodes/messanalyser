// SPDX-License-Identifier: BSD-2-Clause
// Housekeeping thread: camera-offline alerts (every second), snapshot
// retention (hourly), and periodic jobs registered by other parts (e.g.
// saving heatmaps / occupancy learning).
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace ma {

class Maintenance {
public:
    ~Maintenance() { stop(); }

    // fn runs on the maintenance thread every `period_s` seconds. Register before start().
    void every(double period_s, std::function<void()> fn);
    void start();
    void stop();

    // Deletes <dir>/<camera>/<YYYY-MM-DD>/ folders older than `days` days.
    // Returns the number of files removed.
    static int prune_snapshots(const std::string &dir, int days);

private:
    struct Job {
        double period, next;
        std::function<void()> fn;
    };
    std::vector<Job> jobs_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace ma
