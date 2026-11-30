// SPDX-License-Identifier: BSD-2-Clause
// Immutable snapshot of one camera's analysis result, published by the
// analysis thread and read by the SDL overlay (and later the web server).
// All geometry is normalised (0..1) to the video frame.
#pragma once

#include "../core/geometry.h"
#include "session_fsm.h"

#include <opencv2/core.hpp>

#include <optional>
#include <string>
#include <vector>

namespace ma {

struct TableView {
    std::string id, name;
    Polygon poly;
    TableState state = TableState::Free;
    int count = 0;              // stable guest count
    int raw_count = 0;          // people in the zone right now
    int seats = 0;              // cap; 0 = none
    bool over_seats = false;    // the count was clamped to seats
    int dropping = 0;           // lower count waiting out count_drop_s; 0 = none
    bool zoom = false;          // zoom pass on (far table)
    double dwell = 0;           // s since arrival
    std::optional<double> since_staff;
    bool staff_visited = false; // at least one staff visit this session
    double cleaning_for = 0;    // s waiting for cleaning
    uint32_t alerts = 0;        // bitmask of active AlertType values (1 << type)
    uint32_t alerts_unacked = 0;
};

struct TrackView {
    int id = 0;
    Rect box;                   // normalised
    Point vel;                  // normalised units per second
    bool staff = false;
    float staff_score = 0;      // smoothed fused score (0..1)
    bool confirmed = false;
    std::string table;          // table the track is assigned to, if any
};

struct SceneState {
    std::string camera;
    double t = 0;               // monotonic time of the analysed frame
    double analysis_fps = 0;
    double analysis_ms = 0;     // processing time per analysis frame
    std::string detector, tracker;
    std::vector<TableView> tables;
    std::vector<Polygon> ignore;  // ignore zones (normalised)
    std::vector<Polygon> staff_zones;
    std::vector<TrackView> tracks;
    bool reference = false;       // an empty-room reference is in use
    bool uniform = false;         // a staff uniform colour has been learned
    int people = 0;             // confirmed tracks in view
    int staff = 0;              // of which staff
    int occupied = 0;           // tables with a session
    cv::Mat fg_mask;            // debug: detector foreground (may be empty)
};

} // namespace ma
