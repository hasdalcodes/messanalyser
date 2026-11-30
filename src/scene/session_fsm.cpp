// SPDX-License-Identifier: BSD-2-Clause
#include "session_fsm.h"

#include <map>

namespace ma {

std::string_view to_string(TableState s) {
    switch (s) {
    case TableState::Free: return "free";
    case TableState::Arriving: return "arriving";
    case TableState::Occupied: return "occupied";
    case TableState::Vacating: return "vacating";
    case TableState::NeedsCleaning: return "needs_cleaning";
    }
    return "?";
}

std::string_view to_string(SessionEventType t) {
    switch (t) {
    case SessionEventType::Arrived: return "arrived";
    case SessionEventType::CountChanged: return "count_changed";
    case SessionEventType::StaffVisit: return "staff_visit";
    case SessionEventType::Left: return "left";
    case SessionEventType::Cleaned: return "cleaned";
    }
    return "?";
}

std::optional<double> TableSession::since_staff(double now) const {
    if (!has_session())
        return std::nullopt;
    return now - (last_staff_visit_ ? *last_staff_visit_ : session_start_);
}

void TableSession::start_session(double t, std::vector<SessionEvent> &out) {
    state_ = TableState::Occupied;
    session_start_ = t;
    last_staff_visit_.reset();
    first_wait_ = -1;
    max_count_ = pending_count_;
    stable_count_ = pending_count_;
    below_ = false;
    out.push_back({SessionEventType::Arrived, t, stable_count_, 0});
}

void TableSession::track_count(double now, int count, std::vector<SessionEvent> &out) {
    // An empty table is the session FSM's business (VACATING): the last count
    // stays shown meanwhile and a running drop timer is left alone.
    if (count == 0)
        return;
    if (count >= stable_count_) {
        below_ = false;  // rises are taken at once
        if (count == stable_count_)
            return;
    } else {
        if (!below_) {
            below_ = true;
            below_since_ = now;
        }
        below_count_ = count;
        if (now - below_since_ < p_.count_drop_s)
            return;
        below_ = false;
    }
    stable_count_ = count;
    if (stable_count_ > max_count_)
        max_count_ = stable_count_;
    if (has_session())
        out.push_back({SessionEventType::CountChanged, now, stable_count_, 0});
}

void TableSession::track_staff(double now, bool staff_present, std::vector<SessionEvent> &out) {
    if (staff_present != staff_raw_) {
        staff_raw_ = staff_present;
        staff_since_ = now;
        if (!staff_present)
            staff_counted_ = false;
    }
    if (!staff_raw_ || staff_counted_ || now - staff_since_ < p_.staff_min_s)
        return;
    staff_counted_ = true;

    if (has_session()) {
        const bool first = !last_staff_visit_;
        double ref = first ? session_start_ : *last_staff_visit_;
        double wait = staff_since_ - ref;
        if (first)
            first_wait_ = wait;
        last_staff_visit_ = staff_since_;
        out.push_back({SessionEventType::StaffVisit, staff_since_, stable_count_, wait, first});
    } else if (state_ == TableState::NeedsCleaning) {
        state_ = TableState::Free;
        out.push_back({SessionEventType::Cleaned, now, 0, now - cleaning_since_});
    }
}

int TableSession::smooth_count(double now, int guests) {
    int c = guests;
    if (p_.count_window_s > 0) {
        history_.emplace_back(now, guests);
        while (!history_.empty() && now - history_.front().first > p_.count_window_s)
            history_.pop_front();
        // Mode; ties go to the most recent value. Counts are small integers.
        std::map<int, std::pair<int, size_t>> freq;  // count -> (occurrences, last index)
        for (size_t i = 0; i < history_.size(); ++i) {
            auto &f = freq[history_[i].second];
            ++f.first;
            f.second = i;
        }
        int best_n = -1;
        size_t best_last = 0;
        for (auto &[v, f] : freq) {
            if (f.first > best_n || (f.first == best_n && f.second > best_last)) {
                best_n = f.first;
                best_last = f.second;
                c = v;
            }
        }
        if (guests > 0 && c == 0)
            c = 1;  // someone is there right now
    } else {
        history_.clear();
    }
    over_seats_ = p_.seats > 0 && c > p_.seats;
    if (over_seats_)
        c = p_.seats;
    return c;
}

void TableSession::update(double now, int guests, bool staff_present,
                          std::vector<SessionEvent> &out) {
    if (guests < 0)
        guests = 0;
    const int count = smooth_count(now, guests);  // smoothed, seat-capped head count

    switch (state_) {
    case TableState::Free:
        if (guests > 0) {
            state_ = TableState::Arriving;
            cand_start_ = now;
            pending_count_ = count;
        }
        break;

    case TableState::Arriving:
        if (guests == 0) {
            state_ = TableState::Free;
        } else {
            // Party size at arrival: the smoothed count when smoothing is on
            // (the window is full by then), else the largest seen while arriving.
            if (p_.count_window_s > 0 || count > pending_count_)
                pending_count_ = count;
            if (now - cand_start_ >= p_.arrive_s)
                start_session(cand_start_, out);
        }
        break;

    case TableState::Occupied:
        if (guests == 0) {
            state_ = TableState::Vacating;
            empty_since_ = now;
        }
        break;

    case TableState::Vacating:
        if (guests > 0) {
            state_ = TableState::Occupied;
        } else if (now - empty_since_ >= p_.leave_s) {
            state_ = TableState::NeedsCleaning;
            cleaning_since_ = empty_since_;
            cand_active_ = false;
            out.push_back({SessionEventType::Left, empty_since_, max_count_,
                           empty_since_ - session_start_});
            stable_count_ = 0;
            pending_count_ = 0;
        }
        break;

    case TableState::NeedsCleaning:
        if (guests > 0) {
            if (!cand_active_) {
                cand_active_ = true;
                cand_start_ = now;
                pending_count_ = count;
            } else if (p_.count_window_s > 0 || count > pending_count_) {
                pending_count_ = count;
            }
            if (now - cand_start_ >= p_.arrive_s) {
                cand_active_ = false;
                start_session(cand_start_, out);
            }
        } else {
            cand_active_ = false;
            if (p_.cleaning_s > 0 && now - cleaning_since_ >= p_.cleaning_s) {
                state_ = TableState::Free;
                out.push_back({SessionEventType::Cleaned, now, 0, now - cleaning_since_});
            }
        }
        break;
    }

    if (has_session())
        track_count(now, count, out);
    track_staff(now, staff_present, out);
}

void TableSession::reset(double now, std::vector<SessionEvent> &out) {
    if (has_session())
        out.push_back({SessionEventType::Left, now, max_count_, now - session_start_});
    state_ = TableState::Free;
    cand_active_ = false;
    stable_count_ = pending_count_ = max_count_ = 0;
    below_ = false;
    history_.clear();
    over_seats_ = false;
    last_staff_visit_.reset();
    first_wait_ = -1;
}

} // namespace ma
