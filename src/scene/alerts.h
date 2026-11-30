// SPDX-License-Identifier: BSD-2-Clause
// Alert rules, state and delivery.
//
// Rules (thresholds per camera, overridable per table in zones.ucl):
//   waiting_for_staff  seated party: no staff visit for wait_first_s after
//                      arrival, or for wait_repeat_s since the last visit
//   needs_cleaning     table left uncleaned for longer than cleaning_s
//   long_stay          party seated longer than long_stay_s
//   camera_offline     camera disconnected for longer than offline_s
//
// An alert is raised once when its condition becomes true and cleared when
// it stops being true. Acknowledging silences it (no flashing / banner) until
// it clears. Raise / acknowledge / clear are posted as events (SQLite +
// syslog) and raise/clear go to the webhook.
#pragma once

#include "../core/config.h"
#include "../core/event_bus.h"
#include "scene_state.h"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace ma {

enum class AlertType : uint8_t { WaitingForStaff = 0, NeedsCleaning = 1, LongStay = 2, CameraOffline = 3 };

const char *to_string(AlertType t);

struct Alert {
    uint64_t id = 0;
    std::string camera, table;   // table empty for camera alerts
    AlertType type{};
    int64_t raised_ms = 0;
    bool acked = false;
    std::string acked_by;
    std::string message;
};

class WebhookSender;

class AlertManager {
public:
    AlertManager(EventBus &bus, WebhookSender *webhook) : bus_(bus), webhook_(webhook) {}

    // Per analysis step: evaluates table rules for one camera and writes the
    // alert flags into `tables`. Returns alerts raised by this call (the
    // caller takes snapshots of them).
    // `snapshot_path(alert)` may return a path to record with the raise event.
    std::vector<Alert> update_tables(const CameraConfig &cam, std::vector<TableView> &tables,
                                     const std::map<std::string, AlertParams> &per_table,
                                     const std::function<std::string(const Alert &)> &snapshot_path = {});
    // About once a second, from the maintenance thread.
    void update_camera(const CameraConfig &cam, bool connected, double now);

    bool acknowledge(uint64_t id, const std::string &who);
    std::vector<Alert> active() const;

private:
    using Key = std::tuple<std::string, std::string, AlertType>;
    void set(const Key &k, bool on, const std::string &message, std::vector<Alert> *raised,
             const std::function<std::string(const Alert &)> *snapshot_path = nullptr);

    EventBus &bus_;
    WebhookSender *webhook_;
    mutable std::mutex mu_;
    std::map<Key, Alert> active_;
    std::map<std::string, double> offline_since_;
    uint64_t next_id_ = 1;
};

} // namespace ma
