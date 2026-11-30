// SPDX-License-Identifier: BSD-2-Clause
// Live overlay: video, table zones with status/count/timers, person boxes,
// HUD and help panel.
#include "app.h"

#include "../core/clock.h"
#include "../scene/overlay_text.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ma::ui {

namespace {

const Color kText{240, 240, 240};
const Color kPanel{0, 0, 0, 170};
const Color kGuest{80, 170, 255};
const Color kStaff{255, 90, 220};

Color to_color(Rgb c) { return {c.r, c.g, c.b}; }

} // namespace

void App::draw_view(View &v, double now) {
    if (v.tex)
        SDL_RenderTexture(ren_, v.tex, nullptr, &v.video);
    else
        draw_->text(backend_.status(v.idx).status, v.video.x + 20, v.video.y + 40, kText, kPanel);
    if (heat_mode_ && v.heat_tex)
        SDL_RenderTexture(ren_, v.heat_tex, nullptr, &v.video);
    if (show_mask_ && v.mask_tex)
        SDL_RenderTexture(ren_, v.mask_tex, nullptr, &v.video);
    if (!v.scene)
        return;
    if (!ed_.active)
        draw_tables(v, now);
    if (show_tracks_)
        draw_tracks(v, now);

    if (grid_ && !ed_.active) {
        // Per-cell caption in grid mode.
        char b[128];
        snprintf(b, sizeof b, "%s  %d ppl  %d/%zu tables", cam(v).name.c_str(), v.scene->people,
                 v.scene->occupied, v.scene->tables.size());
        draw_->text(b, v.cell.x + 6, v.cell.y + v.cell.h - 22, kText, kPanel, true);
        if (&v == &current())
            draw_->rect_outline(v.cell, {255, 255, 255, 120}, 2);
    }
}

void App::draw_tables(View &v, double now) {
    const bool flash = std::fmod(now, 1.0) < 0.5;
    // Ignore zones: thin grey outline and a small tag.
    for (const auto &poly : v.scene->ignore) {
        std::vector<SDL_FPoint> pts;
        for (auto &p : poly)
            pts.push_back(to_screen(v, p));
        draw_->polyline(pts, true, {160, 160, 160, 170}, 1.5f);
        Rect bb = polygon_bounds(poly);
        SDL_FPoint at = to_screen(v, {bb.x, bb.y});
        draw_->text("ignored", at.x + 3, at.y + 3, {220, 220, 220}, Color{60, 60, 60, 170}, true, 1);
    }
    // Staff-only zones: thin magenta outline and a small tag.
    for (const auto &poly : v.scene->staff_zones) {
        std::vector<SDL_FPoint> pts;
        for (auto &p : poly)
            pts.push_back(to_screen(v, p));
        draw_->polyline(pts, true, kStaff.with_alpha(170), 1.5f);
        Rect bb = polygon_bounds(poly);
        SDL_FPoint at = to_screen(v, {bb.x, bb.y});
        draw_->text("staff area", at.x + 3, at.y + 3, {255, 255, 255}, kStaff.with_alpha(150), true, 1);
    }
    for (const auto &t : v.scene->tables) {
        Color c = to_color(state_color(t.state));
        bool sel = &v == &current() && t.id == selected_table_;
        std::vector<SDL_FPoint> pts;
        pts.reserve(t.poly.size());
        for (auto &p : t.poly)
            pts.push_back(to_screen(v, p));
        draw_->polyline(pts, true, sel ? Color{255, 255, 255} : c, sel ? 4.f : 2.5f);
        if (t.alerts_unacked && flash)  // unacknowledged alert
            draw_->polyline(pts, true, {255, 40, 40}, 6.f);
        if (sel && confirm_ == Confirm::Reset && flash)
            draw_->polyline(pts, true, {255, 0, 0}, 6.f);

        // Label at the top-left of the polygon's bounds.
        const std::string b = table_label(t);
        Rect bb = polygon_bounds(t.poly);
        SDL_FPoint at = to_screen(v, {bb.x, bb.y});
        SDL_FPoint sz = draw_->text_size(b, grid_);
        float x = std::clamp(at.x, v.video.x + 3, v.video.x + v.video.w - sz.x - 3);
        float y = std::max(at.y - sz.y - 4, v.video.y + 3);
        draw_->text(b, x, y, kText, c.with_alpha(200), grid_);
    }
}

void App::draw_tracks(View &v, double now) {
    // Extrapolate boxes between analysis frames so they move smoothly at
    // display rate (capped, so a stalled analysis does not drift away).
    const float dt = float(std::clamp(now - v.scene->t, 0.0, 0.5));
    for (const auto &tk : v.scene->tracks) {
        Rect b = tk.box;
        b.x += tk.vel.x * dt;
        b.y += tk.vel.y * dt;
        SDL_FPoint a = to_screen(v, {b.x, b.y});
        SDL_FRect r{a.x, a.y, b.w * v.video.w, b.h * v.video.h};
        Color c = tk.staff ? kStaff : kGuest;
        if (!tk.confirmed)
            c = c.with_alpha(90);
        draw_->rect_outline(r, c, tk.confirmed ? 2.f : 1.f);
        if (tk.confirmed && !grid_) {
            char id[32];
            snprintf(id, sizeof id, tk.staff ? "#%d staff" : "#%d", tk.id);
            draw_->text(id, r.x + 2, r.y + 2, kText, c.with_alpha(170), true, 1);
        }
    }
}

void App::draw_hud(float w, float h) {
    View &v = current();
    std::vector<std::string> lines;
    char b[256];
    const CameraStatus cs = backend_.status(v.idx);
    snprintf(b, sizeof b, "%s  [%s]  %s%s", cam(v).name.c_str(), cam(v).id.c_str(),
             cs.status.c_str(), backend_.read_only() ? "  · read-only" : "");
    lines.push_back(b);
    double afps = v.scene ? v.scene->analysis_fps : 0, ams = v.scene ? v.scene->analysis_ms : 0;
    snprintf(b, sizeof b, "video %.1f fps · analysis %.1f fps (%.1f ms) · display %.0f fps",
             cs.decode_fps, afps, ams, render_fps_);
    lines.push_back(b);
    if (v.scene) {
        snprintf(b, sizeof b, "%s / %s%s%s · people %d (staff %d) · tables %d/%zu occupied",
                 v.scene->detector.c_str(), v.scene->tracker.c_str(),
                 v.scene->reference ? " · reference" : "", v.scene->uniform ? " · uniform" : "",
                 v.scene->people, v.scene->staff, v.scene->occupied, v.scene->tables.size());
        lines.push_back(b);
    }
    if (ed_.active)
        lines.push_back(ed_.draw_kind == ZoneKind::Table    ? "EDIT ZONES · drawing TABLES (I: next kind) · H: help · E: done"
                        : ed_.draw_kind == ZoneKind::Ignore ? "EDIT ZONES · drawing IGNORE areas (I: next kind) · H: help · E: done"
                                                            : "EDIT ZONES · drawing STAFF-ONLY areas (I: next kind) · H: help · E: done");
    else
        lines.push_back("H: help · E: edit zones · M: heatmap · K: acknowledge · Tab: camera · Q: quit");
    if (heat_mode_)
        lines.push_back(std::string("heatmap: ") + (heat_mode_ == 1 ? "guests" : heat_mode_ == 2 ? "staff" : "everyone") +
                        (heat_window_ == HeatWindow::Hour ? " · last hour" : " · today"));

    float y = 10;
    float maxw = 0;
    for (auto &l : lines)
        maxw = std::max(maxw, draw_->text_size(l).x);
    float lh = draw_->text_size("Ag").y + 2;
    draw_->rect_fill({4, 4, maxw + 16, lh * lines.size() + 10}, kPanel);
    for (auto &l : lines) {
        draw_->text(l, 12, y, kText);
        y += lh;
    }

    if (!toast_.empty() && mono_now() < toast_until_) {
        SDL_FPoint sz = draw_->text_size(toast_);
        // Above the alert panel (bottom-left), if there is one.
        const float lift = alerts_.empty() ? 0.f : (draw_->text_size("Ag", true).y + 3) * float(alerts_.size()) + 16;
        draw_->text(toast_, (w - sz.x) / 2, h - sz.y - 24 - lift, {255, 255, 255}, Color{30, 30, 30, 220},
                    false, 8);
    }
}

void App::draw_help(float w, float h) {
    static const char *lines[] = {
        "View mode",
        "  Tab / Shift+Tab   next / previous camera      1-9  select camera",
        "  G                 grid of all cameras (double-click a cell to focus)",
        "  click table, R    reset that table's session (confirm with Y)",
        "  B                 capture empty-room reference (room must be empty; confirm with Y)",
        "  U, click shirt    learn the staff uniform colour (repeat to add samples)",
        "  Shift+U           forget the learned uniform colour (confirm with Y)",
        "  D                 show detector foreground mask",
        "  M / Shift+M       heatmap: off, guests, staff, everyone / last hour or today",
        "  K                 acknowledge alerts (selected table, or this camera)",
        "  T                 show / hide person boxes",
        "  F                 fullscreen      F12  screenshot      Q  quit",
        "",
        "Zone editor (E)",
        "  click             add a point; click the first point or press Enter to close",
        "  right-click       close polygon (or cancel if < 3 points)",
        "  drag a corner     move that corner;  drag inside a table: move the table",
        "  click a table     select it;  N rename,  Delete remove",
        "  + / -             seats of the selected table: caps its head count (0 = no cap)",
        "  Z                 zoom on/off for the selected table: far tables get an extra",
        "                    CNN pass on a close-up crop (detector cnn / hybrid)",
        "  I                 cycle zone kind: table -> ignore area (TV, window) -> staff-only area",
        "                    (applies to the selected zone, or to the next one you draw)",
        "  A                 suggest tables (learned seating + reference image)",
        "  click suggestion  select it;  Enter accept,  Delete dismiss;  Shift+A accept all",
        "  Esc               cancel drawing / deselect;  E  save and leave the editor",
        "",
        "Counts: \"4+\" = more people detected than the table has seats",
        "Colours: green free · cyan arriving · red occupied · orange away · yellow needs cleaning",
        "Boxes: blue guest · magenta staff · faint = not yet confirmed",
    };
    float lh = draw_->text_size("Ag").y + 3;
    float maxw = 0;
    for (auto *l : lines)
        maxw = std::max(maxw, draw_->text_size(l).x);
    float ph = lh * (sizeof lines / sizeof *lines) + 24;
    float x = (w - maxw) / 2, y = (h - ph) / 2;
    draw_->rect_fill({x - 16, y - 12, maxw + 32, ph}, {0, 0, 0, 215});
    for (auto *l : lines) {
        draw_->text(l, x, y, kText);
        y += lh;
    }
}

} // namespace ma::ui

namespace ma::ui {

// Alert panel, bottom-left: every active alert (all cameras), unacknowledged
// ones flashing.
void App::draw_alerts(float w, float h) {
    if (alerts_.empty())
        return;
    const bool flash = std::fmod(mono_now(), 1.0) < 0.5;
    std::vector<std::pair<std::string, bool>> lines;
    for (auto &a : alerts_) {
        std::string cam_name = a.camera;
        for (auto &c : backend_.cameras())
            if (c.id == a.camera)
                cam_name = c.name;
        std::string l = std::string(a.acked ? "  " : "! ") + a.message +
                        (a.table.empty() ? "" : "  [" + cam_name + "]") +
                        (a.acked ? "  (acknowledged by " + a.acked_by + ")" : "");
        lines.push_back({l, a.acked});
    }
    const float lh = draw_->text_size("Ag", true).y + 3;
    float y = h - 12 - lh * float(lines.size());
    float maxw = 0;
    for (auto &[l, acked] : lines)
        maxw = std::max(maxw, draw_->text_size(l, true).x);
    draw_->rect_fill({4, y - 6, maxw + 16, lh * float(lines.size()) + 10}, {0, 0, 0, 190});
    for (auto &[l, acked] : lines) {
        Color c = acked ? Color{170, 170, 170} : flash ? Color{255, 90, 90} : Color{255, 200, 200};
        draw_->text(l, 12, y, c, std::nullopt, true);
        y += lh;
    }
    (void)w;
}

} // namespace ma::ui
