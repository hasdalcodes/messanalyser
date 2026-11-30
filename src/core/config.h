// SPDX-License-Identifier: BSD-2-Clause
// Application configuration, loaded from a UCL file (libucl).
//
// Layout:
//   general { data_dir; zones_file; db_file; log_level; log_stderr }
//   ui { enabled; width; height; fullscreen; font; font_size }
//   retention { events_days; snapshots_days }
//   defaults { <any camera key> }     # applies to every camera
//   cameras { <id> { url; name; <overrides> } ... }
//
// Every camera key is looked up in the camera block first, then in
// `defaults`, then falls back to the built-in default below.
#pragma once

#include "../scene/session_fsm.h"
#include "../vision/tracker.h"

#include <string>
#include <vector>

namespace ma {

struct ClassicalParams {
    // Background model: "mog2" (OpenCV Gaussian mixture, adapts everywhere,
    // so people who sit still fade into the background after ~history
    // frames) or "selective" (running average that does not learn where
    // foreground is present, so seated people stay detected).
    std::string background = "mog2";
    // Empty-room reference image. Empty = <data_dir>/reference-<camera>.png,
    // loaded at startup if it exists; captured from the UI with B.
    std::string reference_image;
    double learn_rate = 0.01;         // selective: background adaption per analysis frame
    double fg_learn_rate = 0.0002;    // selective: slow absorption inside foreground (ghost removal)
    double warmup_s = 5.0;            // selective: learn everywhere at learn_rate*10 during warm-up
    int diff_threshold = 30;          // selective: per-channel |frame - background| threshold
    bool shadow_suppression = true;
    int mog2_history = 3000;
    double mog2_var_threshold = 24.0;
    double mog2_learn_rate = -1.0;    // -1 = OpenCV automatic
    int open_px = 3;                  // morphology: remove speckle
    int close_px = 9;                 // morphology: join body parts
    // Perspective model: expected person height in analysis-frame pixels at
    // the top and the bottom of the image (linear in y).
    float person_h_top = 40.f;
    float person_h_bottom = 160.f;
    float person_aspect = 0.45f;      // width / height of a person box
    float person_fill = 0.55f;        // fraction of the box covered by foreground
    float min_area_frac = 0.25f;      // blobs smaller than this * person area are ignored
    int max_split = 8;                // max people estimated from one blob
};

struct CnnParams {
    std::string model = "nanodet-plus-m_416";  // <models_dir>/<model>.param / .bin
    int input_size = 416;           // network input width; height follows the frame aspect
    float score_threshold = 0.3f;   // min person confidence (bytetrack: down to tracking.low_score).
                                    // NanoDet (GFL) scores are IoU-aware: good detections ~0.3-0.7.
    float nms_iou = 0.5f;
    float containment = 0.7f;      // also drop a box this much inside a better one (0 = off)
    // Zoom pass for tables marked `zoom` (far tables): crop = table bounds widened
    // by zoom_margin x width each side (and x height below), zoom_up x height above.
    float zoom_margin = 0.5f;
    float zoom_up = 1.5f;
    int threads = 2;                // ncnn CPU threads per inference
};

struct HybridParams {
    double refresh_s = 3.0;         // CNN at least this often (keeps still people counted)
    double max_cnn_fps = 4.0;       // CNN at most this often (motion-triggered runs)
    int min_motion_px = 150;        // foreground pixels inside table zones that count as motion
};

struct StaffParams {
    // Weighted fusion: score = sum(w_i * s_i) / sum(w_i) over available signals.
    double w_heuristic = 1.0;       // standing / moving
    double w_uniform = 2.0;         // learned uniform colour (click-to-sample)
    double w_zone = 3.0;            // has been inside a staff-only zone
    double w_badge = 4.0;           // ArUco marker seen on the person
    double on = 0.6, off = 0.4;     // hysteresis thresholds on the smoothed score
    double smoothing_s = 2.0;       // EMA time constant
    float standing_aspect = 1.8f;   // box height / width above this = standing
    float moving_speed = 0.6f;      // box heights per second above this = moving
    float uniform_match = 0.4f;     // torso back-projection mean that counts as a full match
    std::string aruco_dict = "4X4_50";
    std::vector<int> aruco_ids;     // empty = any marker of the dictionary
    double aruco_fps = 2.0;         // full-resolution marker search rate; 0 = off
    double badge_hold_s = 30.0;     // a seen badge counts this long
    std::string uniform_file;       // default <data_dir>/uniform-<camera>.yml
};

// Alert thresholds (seconds). Per camera; per-table overrides in zones.ucl.
struct AlertParams {
    bool enabled = true;
    double wait_first_s = 300;    // arrival -> first staff visit
    double wait_repeat_s = 900;   // since the last staff visit
    double cleaning_s = 300;      // table waiting to be cleaned
    double long_stay_s = 7200;    // party seated this long
    double offline_s = 30;        // camera disconnected
};

// Local viewer socket (messanalyser-view). Off unless `socket` is set.
struct ViewerConfig {
    std::string socket;                           // e.g. /var/run/messanalyser/view.sock
    std::string group = "messanalyser";           // full control (edit zones, reset, acknowledge)
    std::string readonly_group = "messanalyser-view";  // watch only; owns the socket file
};

struct WebhookConfig {
    std::string url;              // empty = off
    std::string secret;           // signs the body: X-Messanalyser-Signature: sha256=<hex HMAC>
    double timeout_s = 5;
    int retries = 3;
};

// Server-side annotated MJPEG for the web dashboard (only encoded while
// someone watches).
struct MjpegParams {
    double fps = 10;
    int width = 960;
    int quality = 75;
};

struct CameraConfig {
    std::string data_dir;          // copied from general.data_dir (heatmaps, learning)
    std::string id;
    std::string name;
    std::string url;               // rtsp://... or a local file path (testing)
    std::string rtsp_transport = "tcp";
    bool loop = true;              // files: restart at EOF
    bool realtime = true;          // files: pace at native frame rate
    double analysis_fps = 8.0;
    int analysis_width = 640;
    std::string detector = "classical";   // classical | cnn | hybrid
    // centroid | sort | bytetrack. Not set: bytetrack for cnn/hybrid (it uses the
    // confidence scores), centroid for classical (see default_tracker()).
    std::string tracker;
    bool tracker_auto = false;            // tracker was not set in the config| sort | bytetrack
    // Box point that places a person in a zone: seat (angled cameras: a quarter
    // up from the bottom) | foot (box bottom) | center (top-down cameras).
    std::string anchor = "seat";
    SessionParams session;
    TrackerParams tracker_params;
    ClassicalParams classical;
    CnnParams cnn;
    HybridParams hybrid;
    StaffParams staff;
    MjpegParams mjpeg;
    AlertParams alerts;
};

struct WebConfig {
    std::string listen;              // "address:port"; empty = web server off (no default)
    std::string cert, key;           // PEM files (HTTPS is mandatory)
    bool generate_self_signed = false;  // create cert/key if they don't exist
    std::string www_dir = "/usr/local/share/messanalyser/www";
    double session_hours = 12;
};

struct SnapshotConfig {
    bool enabled = true;
    std::vector<std::string> on = {"arrived", "left", "alert"};  // session event types and/or "alert"
    bool blur_people = false;
    int jpeg_quality = 85;
    std::string dir;   // default <data_dir>/snapshots
};

struct UiConfig {
    bool enabled = true;
    int width = 1280;
    int height = 720;
    bool fullscreen = false;
    // SDL render driver: auto | opengl | opengles2 | vulkan | gpu | software
    std::string renderer = "auto";
    std::string font = "/usr/local/share/fonts/dejavu/DejaVuSans.ttf";
    float font_size = 13.f;
};

struct Config {
    std::string path;
    std::string data_dir = "/var/db/messanalyser";
    std::string zones_file;   // default: <data_dir>/zones.ucl
    std::string db_file;      // default: <data_dir>/events.db
    std::string models_dir = "/usr/local/share/messanalyser/models";
    SnapshotConfig snapshots;
    int log_level = 6;        // syslog level, LOG_INFO
    bool log_stderr = false;
    int events_days = 90;
    int snapshots_days = 14;
    UiConfig ui;
    WebConfig web;
    WebhookConfig webhook;
    ViewerConfig viewer;
    std::vector<CameraConfig> cameras;
    std::vector<std::string> warnings;  // non-fatal: logged at startup, printed by --check
};

// The tracker used when a camera sets none.
inline std::string default_tracker(const std::string &detector) {
    return detector == "classical" ? "centroid" : "bytetrack";
}

// Returns false and sets `err` on a parse or validation error.
bool load_config(const std::string &path, Config &out, std::string &err);

} // namespace ma
