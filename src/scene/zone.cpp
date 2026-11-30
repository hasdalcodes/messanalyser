// SPDX-License-Identifier: BSD-2-Clause
#include "zone.h"

#include <ucl.h>

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <sys/stat.h>

namespace ma {

namespace {

std::string quote(const std::string &s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\')
            o += '\\';
        if (c == '\n')
            o += "\\n";
        else
            o += c;
    }
    return o + "\"";
}

double num(const ucl_object_t *o, double def) {
    double d;
    return o && ucl_object_todouble_safe(o, &d) ? d : def;
}

} // namespace

bool ZoneStore::load(std::string &err) {
    struct stat sb;
    if (stat(path_.c_str(), &sb) != 0)
        return errno == ENOENT ? true : (err = path_ + ": " + strerror(errno), false);

    ucl_parser *p = ucl_parser_new(UCL_PARSER_DEFAULT);
    if (!ucl_parser_add_file(p, path_.c_str())) {
        const char *e = ucl_parser_get_error(p);
        err = path_ + ": " + (e ? e : "parse error");
        ucl_parser_free(p);
        return false;
    }
    ucl_object_t *root = ucl_parser_get_object(p);
    ucl_parser_free(p);

    std::map<std::string, std::vector<TableZone>> zones;
    ucl_object_iter_t ci = nullptr;
    const ucl_object_t *cam;
    while ((cam = ucl_object_iterate(root, &ci, true))) {
        auto &list = zones[ucl_object_key(cam)];
        ucl_object_iter_t ti = nullptr;
        const ucl_object_t *tab;
        while ((tab = ucl_object_iterate(cam, &ti, true))) {
            TableZone z;
            z.id = ucl_object_key(tab);
            const char *s;
            const ucl_object_t *n = ucl_object_lookup(tab, "name");
            z.name = n && ucl_object_tostring_safe(n, &s) ? s : z.id;
            const ucl_object_t *k = ucl_object_lookup(tab, "kind");
            if (k && ucl_object_tostring_safe(k, &s)) {
                if (std::string(s) == "ignore")
                    z.kind = ZoneKind::Ignore;
                else if (std::string(s) == "staff")
                    z.kind = ZoneKind::Staff;
            }
            z.arrive_s = num(ucl_object_lookup(tab, "arrive_s"), -1);
            z.leave_s = num(ucl_object_lookup(tab, "leave_s"), -1);
            z.count_drop_s = num(ucl_object_lookup(tab, "count_drop_s"), -1);
            z.seats = int(num(ucl_object_lookup(tab, "seats"), 0));
            if (auto *zo = ucl_object_lookup(tab, "zoom"))
                z.zoom = ucl_object_toboolean(zo);
            for (const char *k : {"wait_first_s", "wait_repeat_s", "cleaning_s", "long_stay_s"})
                if (double v = num(ucl_object_lookup(tab, k), -1); v >= 0)
                    z.alert_overrides[k] = v;
            const ucl_object_t *pts = ucl_object_lookup(tab, "points");
            ucl_object_iter_t pi = nullptr;
            const ucl_object_t *pt;
            while (pts && (pt = ucl_object_iterate(pts, &pi, true))) {
                const ucl_object_t *x = ucl_array_find_index(pt, 0), *y = ucl_array_find_index(pt, 1);
                if (x && y)
                    z.poly.push_back({float(num(x, 0)), float(num(y, 0))});
            }
            if (z.poly.size() >= 3)
                list.push_back(std::move(z));
        }
        std::sort(list.begin(), list.end(),
                  [](const TableZone &a, const TableZone &b) { return a.id < b.id; });
    }
    ucl_object_unref(root);

    std::lock_guard lk(mu_);
    zones_ = std::move(zones);
    ++version_;
    return true;
}

bool ZoneStore::save(std::string &err) const {
    std::string out = "# messanalyser table zones (normalised coordinates). Edited by the UI.\n";
    {
        std::lock_guard lk(mu_);
        for (const auto &[cam, list] : zones_) {
            out += quote(cam) + " {\n";
            for (const auto &z : list) {
                out += "  " + quote(z.id) + " {\n";
                if (z.kind == ZoneKind::Ignore)
                    out += "    kind = \"ignore\";\n";
                else if (z.kind == ZoneKind::Staff)
                    out += "    kind = \"staff\";\n";
                out += "    name = " + quote(z.name) + ";\n";
                if (z.arrive_s >= 0)
                    out += "    arrive_s = " + std::to_string(z.arrive_s) + ";\n";
                if (z.seats > 0)
                    out += "    seats = " + std::to_string(z.seats) + ";\n";
                if (z.zoom)
                    out += "    zoom = true;\n";
                if (z.leave_s >= 0)
                    out += "    leave_s = " + std::to_string(z.leave_s) + ";\n";
                if (z.count_drop_s >= 0)
                    out += "    count_drop_s = " + std::to_string(z.count_drop_s) + ";\n";
                for (auto &[k, v] : z.alert_overrides)
                    out += "    " + k + " = " + std::to_string(v) + ";\n";
                out += "    points = [";
                for (size_t i = 0; i < z.poly.size(); ++i) {
                    char buf[64];
                    snprintf(buf, sizeof buf, "%s[%.5f, %.5f]", i ? ", " : "", z.poly[i].x,
                             z.poly[i].y);
                    out += buf;
                }
                out += "];\n  }\n";
            }
            out += "}\n";
        }
    }
    // Write-then-rename so a crash never leaves a truncated file.
    std::string tmp = path_ + ".tmp";
    FILE *f = fopen(tmp.c_str(), "w");
    if (!f)
        return err = tmp + ": " + strerror(errno), false;
    bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    ok = (fflush(f) == 0) && ok;
    ok = (fsync(fileno(f)) == 0) && ok;
    fclose(f);
    if (!ok || rename(tmp.c_str(), path_.c_str()) != 0) {
        err = path_ + ": " + strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::vector<TableZone> ZoneStore::get(const std::string &camera) const {
    std::lock_guard lk(mu_);
    auto it = zones_.find(camera);
    return it == zones_.end() ? std::vector<TableZone>{} : it->second;
}

void ZoneStore::set(const std::string &camera, std::vector<TableZone> zones) {
    std::lock_guard lk(mu_);
    zones_[camera] = std::move(zones);
    ++version_;
}

uint64_t ZoneStore::version() const {
    std::lock_guard lk(mu_);
    return version_;
}

std::string ZoneStore::next_id(const std::vector<TableZone> &zones, ZoneKind kind) {
    std::set<std::string> used;
    for (auto &z : zones)
        used.insert(z.id);
    const char *prefix = kind == ZoneKind::Ignore ? "X" : kind == ZoneKind::Staff ? "S" : "T";
    for (int i = 1;; ++i) {
        std::string id = prefix + std::to_string(i);
        if (!used.count(id))
            return id;
    }
}

} // namespace ma
