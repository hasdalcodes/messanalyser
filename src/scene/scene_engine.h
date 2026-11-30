// SPDX-License-Identifier: BSD-2-Clause
// Per-camera analysis loop: latest frame -> downscale -> detect -> track ->
// staff scoring -> assign to tables -> session FSMs -> SceneState, events and
// snapshots.
#pragma once

#include "../core/config.h"
#include "../core/event_bus.h"
#include "../core/spsc_slot.h"
#include "../store/snapshot_writer.h"
#include "../video/video_source.h"
#include "../vision/detector.h"
#include "../vision/staff_scorer.h"
#include "../vision/tracker.h"
#include "scene_state.h"
#include "alerts.h"
#include "heatmap.h"
#include "table_suggest.h"
#include "zone.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

struct SwsContext;

namespace ma {

class SceneEngine {
public:
    SceneEngine(const CameraConfig &cfg, std::unique_ptr<Detector> detector,
                const VideoSource &src, ZoneStore &zones, EventBus &bus,
                SnapshotWriter &snapshots, AlertManager *alerts);
    ~SceneEngine();

    void start();
    void stop();
    // --eval: analyse one frame synchronously on the caller's thread (frame.t
    // = media time). Never mix with start().
    void analyse(const Frame &frame) { step(frame); }

    const LatestSlot<SceneState> &scene() const { return scene_; }

    // UI commands (thread-safe; applied on the next analysis frame).
    void reset_table(const std::string &table_id);
    // Save the next analysed frame as this camera's empty-room reference and
    // re-seed the background model with it.
    void capture_reference() { capture_ref_ = true; }
    // Learn the staff uniform colour at a normalised point / forget it.
    void sample_uniform(Point p);
    void clear_uniform() { clear_uniform_ = true; }
    // Result of the last reference capture / uniform sample:
    // 0 = none pending, 1 = done, -1 = failed. Reading clears it.
    int take_reference_result() { return ref_result_.exchange(0); }
    int take_uniform_result() { return uniform_result_.exchange(0); }

    const Heatmap &heatmap() const { return heat_; }
    // Table suggestions from learned sitting positions + reference contours.
    std::vector<Polygon> suggest_tables() const;
    // Persist heatmap and sit learning (maintenance thread / shutdown).
    void save_learning();

private:
    struct Table {
        TableZone zone;
        TableSession session;
    };
    struct PendingSnapshot {
        size_t table;
        std::string label;  // ASCII text burnt into the image
        std::string path;
    };

    void run();
    void step(const Frame &frame);
    void sync_zones();
    void handle_commands(double t);
    void update_reference();
    void update_masks();
    void emit(const std::string &table, const SessionEvent &e, const std::string &detail = {});
    void write_snapshots(const Frame &frame, const std::vector<PendingSnapshot> &pending,
                         const std::vector<Track> &tracks);

    CameraConfig cfg_;
    const VideoSource &src_;
    Anchor anchor_ = Anchor::Seat;   // from cfg_.anchor
    ZoneStore &zones_;
    EventBus &bus_;
    SnapshotWriter &snapshots_;
    AlertManager *alerts_;
    std::unique_ptr<Detector> detector_;
    std::unique_ptr<Tracker> tracker_;
    StaffScorer staff_;
    Heatmap heat_;
    SitLearner sit_;
    double last_step_t_ = -1;
    LatestSlot<SceneState> scene_;

    std::vector<Table> tables_;
    std::vector<Polygon> ignore_, staff_zones_;  // normalised
    std::map<std::string, AlertParams> table_alerts_;  // per-table threshold overrides
    cv::Size masks_size_;                        // analysis size the masks were built for
    uint64_t zones_version_ = 0;

    bool ref_tried_ = false;
    bool has_reference_ = false;
    std::atomic<bool> capture_ref_{false}, clear_uniform_{false};
    std::atomic<int> ref_result_{0}, uniform_result_{0};

    std::mutex cmd_mu_;
    std::vector<std::string> resets_;
    std::optional<Point> uniform_sample_;

    SwsContext *sws_ = nullptr, *sws_full_ = nullptr;
    // Zoom pass: camera-resolution crops of the frame being analysed.
    cv::Mat crop_full(Rect &norm);  // narrows norm to the exact crop
    const AVFrame *cur_av_ = nullptr;           // set only during detect()
    std::map<std::pair<int, int>, SwsContext *> crop_sws_;  // by crop size
    cv::Mat bgr_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    double fps_ = 0;
    double last_stats_t_ = 0;
    double last_occupancy_t_ = -1e9;
    static constexpr double kOccupancySampleS = 300;  // occupancy event every 5 minutes
};

} // namespace ma
