// SPDX-License-Identifier: BSD-2-Clause
#include "alerts.h"

#include "../core/clock.h"
#include "../core/log.h"
#include "../store/webhook.h"
#include "overlay_text.h"

namespace ma {

const char *to_string(AlertType t) {
    switch (t) {
    case AlertType::WaitingForStaff: return "waiting_for_staff";
    case AlertType::NeedsCleaning: return "needs_cleaning";
    case AlertType::LongStay: return "long_stay";
    case AlertType::CameraOffline: return "camera_offline";
    }
    return "?";
}

void AlertManager::set(const Key &k, bool on, const std::string &message, std::vector<Alert> *raised,
                       const std::function<std::string(const Alert &)> *snapshot_path) {
    auto it = active_.find(k);
    const auto &[camera, table, type] = k;
    if (on && it == active_.end()) {
        Alert a;
        a.id = next_id_++;
        a.camera = camera;
        a.table = table;
        a.type = type;
        a.raised_ms = wall_ms();
        a.message = message;
        active_[k] = a;
        LOGW("ALERT %s: %s", to_string(type), message.c_str());
        std::string detail = std::string(to_string(type)) + ": " + message;
        if (snapshot_path && *snapshot_path)
            if (std::string p = (*snapshot_path)(a); !p.empty())
                detail += "\nsnapshot=" + p;
        bus_.post({a.raised_ms, camera, table, "alert_raised", 0, 0, detail});
        if (webhook_)
            webhook_->send_alert("raised", a);
        if (raised)
            raised->push_back(a);
    } else if (!on && it != active_.end()) {
        Alert a = it->second;
        active_.erase(it);
        LOGI("alert cleared %s: %s %s", to_string(type), camera.c_str(), table.c_str());
        bus_.post({wall_ms(), camera, table, "alert_cleared", 0, double(wall_ms() - a.raised_ms) / 1000,
                   to_string(type)});
        if (webhook_)
            webhook_->send_alert("cleared", a);
    }
}

std::vector<Alert> AlertManager::update_tables(const CameraConfig &cam, std::vector<TableView> &tables,
                                               const std::map<std::string, AlertParams> &per_table,
                                               const std::function<std::string(const Alert &)> &snapshot_path) {
    std::vector<Alert> raised;
    std::lock_guard lk(mu_);
    for (auto &t : tables) {
        auto pit = per_table.find(t.id);
        const AlertParams &p = pit != per_table.end() ? pit->second : cam.alerts;
        const bool seated = t.state == TableState::Occupied || t.state == TableState::Vacating;
        const double wait = t.since_staff.value_or(0);
        const double limit = t.staff_visited ? p.wait_repeat_s : p.wait_first_s;

        const bool waiting = p.enabled && seated && wait >= limit;
        const bool cleaning = p.enabled && t.state == TableState::NeedsCleaning && t.cleaning_for >= p.cleaning_s;
        const bool long_stay = p.enabled && seated && t.dwell >= p.long_stay_s;

        set({cam.id, t.id, AlertType::WaitingForStaff}, waiting,
            t.name + (t.staff_visited ? ": no staff visit for " : ": no staff since arrival, ") +
                short_dur(wait),
            &raised, &snapshot_path);
        set({cam.id, t.id, AlertType::NeedsCleaning}, cleaning,
            t.name + ": waiting to be cleaned for " + short_dur(t.cleaning_for), &raised, &snapshot_path);
        set({cam.id, t.id, AlertType::LongStay}, long_stay,
            t.name + ": party seated for " + short_dur(t.dwell), &raised, &snapshot_path);

        t.alerts = t.alerts_unacked = 0;
        for (AlertType ty : {AlertType::WaitingForStaff, AlertType::NeedsCleaning, AlertType::LongStay}) {
            auto it = active_.find({cam.id, t.id, ty});
            if (it == active_.end())
                continue;
            t.alerts |= 1u << unsigned(ty);
            if (!it->second.acked)
                t.alerts_unacked |= 1u << unsigned(ty);
        }
    }
    // Tables that disappeared (zone deleted): clear their alerts.
    std::vector<Key> gone;
    for (auto &[k, a] : active_) {
        if (std::get<0>(k) != cam.id || std::get<2>(k) == AlertType::CameraOffline)
            continue;
        bool found = false;
        for (auto &t : tables)
            found |= t.id == std::get<1>(k);
        if (!found)
            gone.push_back(k);
    }
    for (auto &k : gone)
        set(k, false, "", nullptr);
    return raised;
}

void AlertManager::update_camera(const CameraConfig &cam, bool connected, double now) {
    std::lock_guard lk(mu_);
    if (connected) {
        offline_since_.erase(cam.id);
        set({cam.id, "", AlertType::CameraOffline}, false, "", nullptr);
        return;
    }
    auto [it, inserted] = offline_since_.try_emplace(cam.id, now);
    const double down = now - it->second;
    if (cam.alerts.enabled && down >= cam.alerts.offline_s)
        set({cam.id, "", AlertType::CameraOffline}, true,
            cam.name + ": camera offline for " + short_dur(down), nullptr);
}

bool AlertManager::acknowledge(uint64_t id, const std::string &who) {
    std::lock_guard lk(mu_);
    for (auto &[k, a] : active_) {
        if (a.id != id)
            continue;
        if (!a.acked) {
            a.acked = true;
            a.acked_by = who;
            LOGI("alert %llu (%s) acknowledged by %s", (unsigned long long)id, to_string(a.type), who.c_str());
            bus_.post({wall_ms(), a.camera, a.table, "alert_ack", 0, 0, std::string(to_string(a.type)) + " by " + who});
        }
        return true;
    }
    return false;
}

std::vector<Alert> AlertManager::active() const {
    std::lock_guard lk(mu_);
    std::vector<Alert> out;
    for (auto &[k, a] : active_)
        out.push_back(a);
    return out;
}

} // namespace ma
