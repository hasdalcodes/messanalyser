// SPDX-License-Identifier: BSD-2-Clause
// Table zones per camera, persisted in zones.ucl and edited from the UI.
// Polygon coordinates are normalised (0..1) so they survive resolution changes.
//
//   <camera-id> {
//     <table-id> { name = "Table 4"; points = [[0.1, 0.2], ...]; arrive_s = 10; leave_s = 60;
//                  seats = 4; count_drop_s = 20; zoom = true; }
//     <ignore-id> { kind = "ignore"; points = [...]; }   # TV, window, mirror: never detect here
//     <staff-id> { kind = "staff"; points = [...]; }     # kitchen, bar: people here are staff
//   }
#pragma once

#include "../core/geometry.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace ma {

enum class ZoneKind { Table, Ignore, Staff };

struct TableZone {
    std::string id;          // T<n> tables, X<n> ignore zones, S<n> staff-only zones
    ZoneKind kind = ZoneKind::Table;
    std::string name;
    Polygon poly;            // normalised coordinates
    double arrive_s = -1;    // per-table override; <0 = camera default
    double leave_s = -1;
    double count_drop_s = -1; // per-table override of session.count_drop_s; <0 = camera default
    int seats = 0;           // head-count cap (duplicate detections); 0 = none
    bool zoom = false;       // extra CNN pass on a camera-resolution crop (far tables)
    // Alert threshold overrides (s): wait_first_s, wait_repeat_s, cleaning_s, long_stay_s.
    std::map<std::string, double> alert_overrides;
};

class ZoneStore {
public:
    explicit ZoneStore(std::string path) : path_(std::move(path)) {}

    bool load(std::string &err);  // a missing file is not an error
    bool save(std::string &err) const;

    std::vector<TableZone> get(const std::string &camera) const;
    void set(const std::string &camera, std::vector<TableZone> zones);
    uint64_t version() const;
    const std::string &path() const { return path_; }

    // Next free id with the kind's prefix (T, X or S) within `zones`.
    static std::string next_id(const std::vector<TableZone> &zones, ZoneKind kind);

private:
    std::string path_;
    mutable std::mutex mu_;
    std::map<std::string, std::vector<TableZone>> zones_;
    uint64_t version_ = 1;
};

} // namespace ma
