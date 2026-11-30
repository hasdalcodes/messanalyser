// SPDX-License-Identifier: BSD-2-Clause
// Per-table occupancy session state machine with debouncing.
//
//   FREE --people--> ARRIVING --held arrive_s--> OCCUPIED
//   ARRIVING --empty--> FREE                     (passer-by, no event)
//   OCCUPIED --empty--> VACATING --people--> OCCUPIED  (short absence forgiven)
//   VACATING --empty leave_s--> NEEDS_CLEANING   (emit Left)
//   NEEDS_CLEANING --staff visit | cleaning_s elapsed--> FREE (emit Cleaned)
//   NEEDS_CLEANING --people held arrive_s--> OCCUPIED (new party, uncleaned)
//
// Head counts: the mode over count_window_s, capped at the seats. A higher
// count is taken at once; a lower one only after it has held count_drop_s, so a
// guest missed for a few seconds (back to the camera) does not dip the count.
#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string_view>
#include <vector>

namespace ma {

enum class TableState : uint8_t { Free, Arriving, Occupied, Vacating, NeedsCleaning };

std::string_view to_string(TableState s);

struct SessionParams {
    double arrive_s = 10.0;       // N: people present this long => arrival
    double leave_s = 60.0;        // M: empty this long => party left
    double cleaning_s = 300.0;    // auto-clear NEEDS_CLEANING; <=0 = never
    double count_window_s = 3.0;  // head count = mode of the counts over this window; 0 = off
    double count_drop_s = 10.0;   // a lower count must hold this long to be shown
    double staff_min_s = 2.0;     // staff must be present this long to count as a visit
    int seats = 0;                // per table: reported counts never exceed this; 0 = no cap
};

enum class SessionEventType : uint8_t { Arrived, CountChanged, StaffVisit, Left, Cleaned };

std::string_view to_string(SessionEventType t);

struct SessionEvent {
    SessionEventType type;
    double t;          // monotonic time of the event (Arrived: back-dated to first sighting)
    int count = 0;     // stable guest count (Arrived/CountChanged), max count (Left)
    double value = 0;  // Left: session duration s; StaffVisit: wait since arrival/last visit s
    bool first = false; // StaffVisit: the first visit of this session (value = wait since arrival)
};

class TableSession {
public:
    explicit TableSession(SessionParams p = {}) : p_(p) {}

    // Feed one observation. `guests` = people judged to be guests in the zone,
    // `staff_present` = at least one staff member at the table.
    // Appends any events to `out`.
    void update(double now, int guests, bool staff_present, std::vector<SessionEvent> &out);

    // Operator override from the UI.
    void reset(double now, std::vector<SessionEvent> &out);

    TableState state() const { return state_; }
    int stable_count() const { return stable_count_; }
    // The smoothed count went above the table's seats and was clamped.
    bool over_seats() const { return over_seats_; }
    // A lower count waiting out count_drop_s (0 = none): the screen shows
    // the held count with this as a hint.
    int dropping_to() const { return has_session() && below_ ? below_count_ : 0; }
    bool has_session() const {
        return state_ == TableState::Occupied || state_ == TableState::Vacating;
    }
    // Seconds since the party arrived (0 when no session).
    double dwell(double now) const { return has_session() ? now - session_start_ : 0.0; }
    // Seconds since the last staff visit during this session, or since arrival if none.
    std::optional<double> since_staff(double now) const;
    bool staff_visited() const { return last_staff_visit_.has_value(); }
    // Seconds the table has been waiting to be cleaned (0 unless NEEDS_CLEANING).
    double cleaning_for(double now) const {
        return state_ == TableState::NeedsCleaning ? now - cleaning_since_ : 0.0;
    }
    double first_wait() const { return first_wait_; }  // arrival -> first staff visit
    const SessionParams &params() const { return p_; }
    void set_params(const SessionParams &p) { p_ = p; }

private:
    void start_session(double t, std::vector<SessionEvent> &out);
    void track_count(double now, int count, std::vector<SessionEvent> &out);
    // Mode of the recent raw counts (ties: the most recent), clamped to seats.
    int smooth_count(double now, int guests);
    void track_staff(double now, bool staff_present, std::vector<SessionEvent> &out);

    SessionParams p_;
    TableState state_ = TableState::Free;
    double cand_start_ = 0;       // first sighting while ARRIVING / NEEDS_CLEANING
    bool cand_active_ = false;
    double session_start_ = 0;
    double empty_since_ = 0;
    double cleaning_since_ = 0;

    int stable_count_ = 0;
    int pending_count_ = 0;       // party size while ARRIVING / new party in NEEDS_CLEANING
    bool below_ = false;          // smoothed count is below stable_count_ ...
    double below_since_ = 0;      // ... since this time
    int below_count_ = 0;         // ... at this value (latest)
    int max_count_ = 0;
    std::deque<std::pair<double, int>> history_;  // (t, raw guests) within count_window_s
    bool over_seats_ = false;

    bool staff_raw_ = false;
    double staff_since_ = 0;
    bool staff_counted_ = false;  // current presence already emitted as a visit
    std::optional<double> last_staff_visit_;
    double first_wait_ = -1;
};

} // namespace ma
