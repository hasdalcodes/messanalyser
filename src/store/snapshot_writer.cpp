// SPDX-License-Identifier: BSD-2-Clause
#include "snapshot_writer.h"

#include "../core/fsutil.h"
#include "../core/log.h"

#include <opencv2/imgcodecs.hpp>

#include <pthread_np.h>

#include <algorithm>
#include <ctime>

namespace ma {

namespace {
constexpr size_t kMaxQueue = 16;

std::string safe(const std::string &s) {
    std::string o = s;
    for (char &c : o)
        if (!isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_')
            c = '_';
    return o;
}
} // namespace

SnapshotWriter::SnapshotWriter(const SnapshotConfig &cfg) : cfg_(cfg) {}

SnapshotWriter::~SnapshotWriter() { stop(); }

void SnapshotWriter::start() {
    if (!cfg_.enabled)
        return;
    thread_ = std::thread([this] {
        pthread_set_name_np(pthread_self(), "ma-snapshots");
        run();
    });
}

void SnapshotWriter::stop() {
    {
        std::lock_guard lk(mu_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable())
        thread_.join();
}

bool SnapshotWriter::wants(const std::string &type) const {
    return cfg_.enabled && std::find(cfg_.on.begin(), cfg_.on.end(), type) != cfg_.on.end();
}

std::string SnapshotWriter::path_for(const std::string &camera, const std::string &table,
                                     const std::string &type, int64_t wall_ms) const {
    time_t secs = time_t(wall_ms / 1000);
    struct tm tm;
    localtime_r(&secs, &tm);
    char day[16], hms[16];
    strftime(day, sizeof day, "%Y-%m-%d", &tm);
    strftime(hms, sizeof hms, "%H%M%S", &tm);
    return cfg_.dir + "/" + safe(camera) + "/" + day + "/" + hms + "-" + safe(table) + "-" +
           safe(type) + ".jpg";
}

void SnapshotWriter::submit(cv::Mat image, std::string path) {
    if (!cfg_.enabled)
        return;
    {
        std::lock_guard lk(mu_);
        if (q_.size() >= kMaxQueue) {
            LOGW("snapshots: queue full, dropping %s", path.c_str());
            return;
        }
        q_.emplace_back(std::move(image), std::move(path));
    }
    cv_.notify_one();
}

void SnapshotWriter::run() {
    const std::vector<int> params = {cv::IMWRITE_JPEG_QUALITY, cfg_.jpeg_quality};
    for (;;) {
        std::pair<cv::Mat, std::string> job;
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [&] { return stopping_ || !q_.empty(); });
            if (q_.empty())
                return;  // stopping, queue drained
            job = std::move(q_.front());
            q_.pop_front();
        }
        const std::string &path = job.second;
        if (!mkdirs(path.substr(0, path.rfind('/')))) {
            LOGE("snapshots: cannot create directory for %s", path.c_str());
            continue;
        }
        try {
            if (!cv::imwrite(path, job.first, params))
                LOGE("snapshots: cannot write %s", path.c_str());
            else
                LOGD("snapshot %s", path.c_str());
        } catch (const cv::Exception &e) {
            LOGE("snapshots: %s: %s", path.c_str(), e.what());
        }
    }
}

} // namespace ma
