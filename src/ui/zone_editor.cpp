// SPDX-License-Identifier: BSD-2-Clause
// Table-zone editor inside the SDL window. Edits the current camera's zones;
// every completed change is written to the ZoneStore and saved to disk, and
// the analysis thread picks it up on its next frame.
#include "app.h"

#include "../core/log.h"

#include <algorithm>
#include <cmath>

namespace ma::ui {

namespace {

constexpr float kGrab = 9.f;  // px radius for grabbing a vertex

float dist(SDL_FPoint a, SDL_FPoint b) { return std::hypot(a.x - b.x, a.y - b.y); }

} // namespace

void App::editor_enter() {
    ed_ = Editor{};
    ed_.active = true;
    ed_.zones = backend_.zones(cur_);
    grid_ = false;
    selected_table_.clear();
    confirm_ = Confirm::None;
    toast("Zone editor: click to draw a table, H for help", 4);
}

void App::editor_leave() {
    if (ed_.renaming)
        SDL_StopTextInput(win_);
    ed_ = Editor{};
    toast("Zones saved to " + backend_.zones_location(), 2.5);
}

void App::editor_commit() {
    backend_.set_zones(cur_, ed_.zones);  // failures come back as a message
}

void App::editor_close_polygon() {
    if (ed_.drawing.size() < 3) {
        ed_.drawing.clear();
        toast("A table needs at least 3 points", 2);
        return;
    }
    TableZone z;
    z.kind = ed_.draw_kind;
    z.id = ZoneStore::next_id(ed_.zones, z.kind);
    z.name = z.id;
    z.poly = std::move(ed_.drawing);
    ed_.drawing.clear();
    ed_.zones.push_back(std::move(z));
    ed_.selected = int(ed_.zones.size()) - 1;
    editor_commit();
    toast(ed_.draw_kind == ZoneKind::Table    ? "Added table " + ed_.zones.back().id + " (N to rename)"
          : ed_.draw_kind == ZoneKind::Ignore ? "Added ignore area " + ed_.zones.back().id
                                              : "Added staff-only area " + ed_.zones.back().id,
          2.5);
}

bool App::editor_mouse_down(View &v, float x, float y, int button) {
    if (&v != &current())
        return false;
    SDL_FPoint m{x, y};
    Point p = to_norm(v, x, y);

    if (button == SDL_BUTTON_RIGHT) {
        if (!ed_.drawing.empty())
            editor_close_polygon();
        return true;
    }
    if (button != SDL_BUTTON_LEFT || ed_.renaming)
        return false;

    if (!ed_.drawing.empty()) {
        // Clicking the first point closes the polygon.
        if (ed_.drawing.size() >= 3 && dist(m, to_screen(v, ed_.drawing.front())) <= kGrab)
            editor_close_polygon();
        else
            ed_.drawing.push_back(p);
        return true;
    }
    // Grab a vertex (selected zone first, then any).
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < int(ed_.zones.size()); ++i) {
            if ((pass == 0) != (i == ed_.selected))
                continue;
            auto &poly = ed_.zones[i].poly;
            for (int j = 0; j < int(poly.size()); ++j) {
                if (dist(m, to_screen(v, poly[j])) <= kGrab) {
                    ed_.selected = i;
                    ed_.drag = Editor::Drag::Vertex;
                    ed_.drag_vertex = j;
                    return true;
                }
            }
        }
    }
    // A suggestion under the cursor: select it (Enter accepts, Delete dismisses).
    for (int i = int(ed_.suggestions.size()) - 1; i >= 0; --i)
        if (point_in_polygon(ed_.suggestions[size_t(i)], p)) {
            ed_.sel_suggestion = i;
            ed_.selected = -1;
            return true;
        }
    ed_.sel_suggestion = -1;
    // Inside a zone: select and start moving it.
    for (int i = int(ed_.zones.size()) - 1; i >= 0; --i) {
        if (point_in_polygon(ed_.zones[i].poly, p)) {
            ed_.selected = i;
            ed_.drag = Editor::Drag::Move;
            ed_.drag_last = p;
            return true;
        }
    }
    // Empty space: start a new polygon.
    ed_.selected = -1;
    ed_.drawing.push_back(p);
    return true;
}

void App::editor_mouse_move(View &v, float x, float y) {
    if (ed_.drag == Editor::Drag::None || ed_.selected < 0)
        return;
    Point p = to_norm(v, x, y);
    p.x = std::clamp(p.x, 0.f, 1.f);
    p.y = std::clamp(p.y, 0.f, 1.f);
    auto &poly = ed_.zones[ed_.selected].poly;
    if (ed_.drag == Editor::Drag::Vertex) {
        poly[ed_.drag_vertex] = p;
    } else {
        float dx = p.x - ed_.drag_last.x, dy = p.y - ed_.drag_last.y;
        for (auto &q : poly) {
            q.x += dx;
            q.y += dy;
        }
        ed_.drag_last = p;
    }
    ed_.modified = true;
}

void App::editor_mouse_up() {
    if (ed_.drag != Editor::Drag::None && ed_.modified)
        editor_commit();
    ed_.drag = Editor::Drag::None;
    ed_.modified = false;
}

void App::editor_text(const char *text) {
    if (ed_.renaming)
        ed_.name_buf += text;
}

bool App::editor_key(const SDL_KeyboardEvent &k) {
    if (ed_.renaming) {
        switch (k.key) {
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (!ed_.name_buf.empty() && ed_.selected >= 0) {
                ed_.zones[ed_.selected].name = ed_.name_buf;
                editor_commit();
            }
            [[fallthrough]];
        case SDLK_ESCAPE:
            ed_.renaming = false;
            SDL_StopTextInput(win_);
            break;
        case SDLK_BACKSPACE:
            // Remove one UTF-8 code point.
            while (!ed_.name_buf.empty()) {
                unsigned char c = ed_.name_buf.back();
                ed_.name_buf.pop_back();
                if ((c & 0xC0) != 0x80)
                    break;
            }
            break;
        default:
            break;
        }
        return true;  // swallow all keys while typing
    }

    // A suggestion is selected: Enter accepts it, Delete/Backspace dismisses it.
    if (ed_.sel_suggestion >= 0 && ed_.drawing.empty()) {
        if (k.key == SDLK_RETURN || k.key == SDLK_KP_ENTER) {
            editor_accept_suggestion(ed_.sel_suggestion);
            return true;
        }
        if (k.key == SDLK_DELETE || k.key == SDLK_BACKSPACE) {
            ed_.suggestions.erase(ed_.suggestions.begin() + ed_.sel_suggestion);
            ed_.sel_suggestion = -1;
            toast("Suggestion dismissed", 1.5);
            return true;
        }
    }
    switch (k.key) {
    case SDLK_A:
        if (k.mod & SDL_KMOD_SHIFT) {
            int n = int(ed_.suggestions.size());
            while (!ed_.suggestions.empty())
                editor_accept_suggestion(0);
            toast(n ? "Accepted " + std::to_string(n) + " suggested table(s)" : "No suggestions to accept (press A first)", 2.5);
        } else {
            backend_.request_suggestions(cur_);
            ed_.waiting_suggestions = true;
            toast("Looking for tables...", 2);
        }
        return true;
    case SDLK_E:
        editor_leave();
        return true;
    case SDLK_ESCAPE:
        if (!ed_.drawing.empty())
            ed_.drawing.clear();
        else if (ed_.selected >= 0)
            ed_.selected = -1;
        else
            editor_leave();
        return true;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        if (!ed_.drawing.empty())
            editor_close_polygon();
        return true;
    case SDLK_BACKSPACE:
        if (!ed_.drawing.empty()) {
            ed_.drawing.pop_back();  // undo last point
            return true;
        }
        [[fallthrough]];
    case SDLK_DELETE:
        if (ed_.selected >= 0) {
            std::string id = ed_.zones[ed_.selected].id;
            ed_.zones.erase(ed_.zones.begin() + ed_.selected);
            ed_.selected = -1;
            editor_commit();
            toast("Deleted " + id, 2);
        }
        return true;
    case SDLK_I: {
        auto next_kind = [](ZoneKind k) {
            return k == ZoneKind::Table ? ZoneKind::Ignore
                   : k == ZoneKind::Ignore ? ZoneKind::Staff
                                           : ZoneKind::Table;
        };
        auto kind_name = [](ZoneKind k) {
            return k == ZoneKind::Table    ? std::string("table")
                   : k == ZoneKind::Ignore ? std::string("ignore area (TV, window, mirror)")
                                           : std::string("staff-only area (kitchen, bar)");
        };
        if (ed_.selected >= 0) {
            // Convert the selected zone; it gets a fresh id of the new kind.
            auto &z = ed_.zones[ed_.selected];
            ZoneKind nk = next_kind(z.kind);
            std::vector<TableZone> others = ed_.zones;
            others.erase(others.begin() + ed_.selected);
            bool default_name = z.name == z.id;
            z.kind = nk;
            z.id = ZoneStore::next_id(others, nk);
            if (default_name)
                z.name = z.id;
            editor_commit();
            toast(z.id + " is now a " + kind_name(nk), 2);
        } else if (ed_.drawing.empty()) {
            ed_.draw_kind = next_kind(ed_.draw_kind);
            toast("Drawing: " + kind_name(ed_.draw_kind), 2);
        }
        return true;
    }
    case SDLK_EQUALS:  // '+' without shift on most layouts
    case SDLK_PLUS:
    case SDLK_KP_PLUS:
    case SDLK_MINUS:
    case SDLK_KP_MINUS:
        if (ed_.selected >= 0 && ed_.zones[ed_.selected].kind == ZoneKind::Table) {
            auto &z = ed_.zones[ed_.selected];
            const bool up = k.key != SDLK_MINUS && k.key != SDLK_KP_MINUS;
            z.seats = std::clamp(z.seats + (up ? 1 : -1), 0, 99);
            editor_commit();
            toast(z.seats ? z.id + ": " + std::to_string(z.seats) + " seats (count capped)"
                          : z.id + ": no seat cap", 1.5);
        }
        return true;
    case SDLK_Z:
        if (ed_.selected >= 0 && ed_.zones[ed_.selected].kind == ZoneKind::Table) {
            auto &z = ed_.zones[ed_.selected];
            z.zoom = !z.zoom;
            editor_commit();
            toast(z.zoom ? z.id + ": zoom on (extra CNN pass on a close-up crop)"
                         : z.id + ": zoom off", 2);
        }
        return true;
    case SDLK_N:
        if (ed_.selected >= 0) {
            ed_.renaming = true;
            ed_.name_buf.clear();
            SDL_StartTextInput(win_);
        }
        return true;
    case SDLK_TAB:
    case SDLK_G:
    case SDLK_1: case SDLK_2: case SDLK_3: case SDLK_4: case SDLK_5:
    case SDLK_6: case SDLK_7: case SDLK_8: case SDLK_9:
        toast("Leave the editor (E) before switching cameras", 2);
        return true;
    default:
        return false;  // H, D, F, F12, Q handled by the view
    }
}

void App::editor_draw(View &v) {
    // Dim the video slightly so zones stand out.
    draw_->rect_fill(v.video, {0, 0, 0, 60});
    // Suggested tables: dashed outlines (selected one brighter).
    for (int i = 0; i < int(ed_.suggestions.size()); ++i) {
        const auto &poly = ed_.suggestions[size_t(i)];
        const bool sel = i == ed_.sel_suggestion;
        const Color c = sel ? Color{140, 255, 140} : Color{120, 230, 120, 200};
        for (size_t j = 0; j < poly.size(); ++j) {
            SDL_FPoint a = to_screen(v, poly[j]), b = to_screen(v, poly[(j + 1) % poly.size()]);
            float len = std::hypot(b.x - a.x, b.y - a.y);
            for (float s = 0; s < len; s += 12) {  // 7 px dash, 5 px gap
                float e = std::min(len, s + 7);
                draw_->line({a.x + (b.x - a.x) * s / len, a.y + (b.y - a.y) * s / len},
                            {a.x + (b.x - a.x) * e / len, a.y + (b.y - a.y) * e / len}, c, sel ? 3.f : 2.f);
            }
        }
        Rect bb = polygon_bounds(poly);
        SDL_FPoint at = to_screen(v, {bb.x, bb.y});
        draw_->text(sel ? "suggested table: Enter accept, Delete dismiss" : "suggested", at.x, at.y - 18, {255, 255, 255},
                    Color{30, 110, 30, 200}, true);
    }
    for (int i = 0; i < int(ed_.zones.size()); ++i) {
        const auto &z = ed_.zones[i];
        bool sel = i == ed_.selected;
        std::vector<SDL_FPoint> pts;
        for (auto &p : z.poly)
            pts.push_back(to_screen(v, p));
        Color c = sel                           ? Color{255, 255, 255}
                  : z.kind == ZoneKind::Ignore ? Color{170, 170, 170}
                  : z.kind == ZoneKind::Staff  ? Color{255, 90, 220}
                                               : Color{120, 220, 255};
        draw_->polyline(pts, true, c, sel ? 3.f : 2.f);
        for (auto &p : pts)
            draw_->handle(p, sel ? 5.f : 3.5f, c);
        Rect bb = polygon_bounds(z.poly);
        SDL_FPoint at = to_screen(v, {bb.x, bb.y});
        std::string label = z.id == z.name ? z.id : z.id + " · " + z.name;
        if (z.kind == ZoneKind::Ignore)
            label += " · ignore";
        else if (z.kind == ZoneKind::Staff)
            label += " · staff only";
        else {
            if (z.seats > 0)
                label += " · " + std::to_string(z.seats) + " seats";
            if (z.zoom)
                label += " · zoom";
        }
        if (sel && ed_.renaming)
            label = z.id + " · name: " + ed_.name_buf + "_";
        draw_->text(label, at.x, at.y - 20, {255, 255, 255}, Color{0, 0, 0, 190});
    }
    if (!ed_.drawing.empty()) {
        std::vector<SDL_FPoint> pts;
        for (auto &p : ed_.drawing)
            pts.push_back(to_screen(v, p));
        float mx, my;
        SDL_GetMouseState(&mx, &my);
        SDL_RenderCoordinatesFromWindow(ren_, mx, my, &mx, &my);
        pts.push_back({mx, my});  // rubber band to the cursor
        Color c = ed_.draw_kind == ZoneKind::Ignore  ? Color{200, 200, 200}
                  : ed_.draw_kind == ZoneKind::Staff ? Color{255, 90, 220}
                                                     : Color{255, 220, 0};
        draw_->polyline(pts, false, c, 2.f);
        for (size_t i = 0; i + 1 < pts.size(); ++i)
            draw_->handle(pts[i], i == 0 ? 6.f : 4.f, c);
    }
}

} // namespace ma::ui

namespace ma::ui {

void App::editor_accept_suggestion(int i) {
    if (i < 0 || i >= int(ed_.suggestions.size()))
        return;
    TableZone z;
    z.kind = ZoneKind::Table;
    z.id = ZoneStore::next_id(ed_.zones, z.kind);
    z.name = z.id;
    z.poly = ed_.suggestions[size_t(i)];
    ed_.suggestions.erase(ed_.suggestions.begin() + i);
    ed_.sel_suggestion = -1;
    ed_.zones.push_back(std::move(z));
    ed_.selected = int(ed_.zones.size()) - 1;
    editor_commit();
    toast("Added table " + ed_.zones.back().id + " from a suggestion (drag corners to adjust, N to rename)", 3);
}

} // namespace ma::ui
