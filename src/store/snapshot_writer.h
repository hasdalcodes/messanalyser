// SPDX-License-Identifier: BSD-2-Clause
// Writes event snapshots (JPEG) on its own thread so analysis never waits on
// encoding or disk I/O. Layout: <dir>/<camera>/<YYYY-MM-DD>/<HHMMSS>-<table>-<type>.jpg
#pragma once

#include "../core/config.h"

#include <opencv2/core.hpp>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace ma {

class SnapshotWriter {
public:
    explicit SnapshotWriter(const SnapshotConfig &cfg);
    ~SnapshotWriter();

    void start();
    void stop();

    bool wants(const std::string &event_type) const;
    bool blur_people() const { return cfg_.blur_people; }
    // Path the snapshot for this event will be written to.
    std::string path_for(const std::string &camera, const std::string &table,
                         const std::string &type, int64_t wall_ms) const;
    // Queues an image (takes a reference, no copy). Drops it if the queue is full.
    void submit(cv::Mat image, std::string path);

private:
    void run();

    SnapshotConfig cfg_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::pair<cv::Mat, std::string>> q_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace ma
