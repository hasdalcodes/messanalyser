// SPDX-License-Identifier: BSD-2-Clause
// SDL3 window: live video per camera with the analysis overlay, HUD, alerts,
// heatmap, and the table-zone editor (with auto-suggest). Talks to the
// analysis through a Backend (in-process or the service via messanalyser-view).
// Runs on the main thread.
#pragma once

#include "../core/config.h"
#include "backend.h"
#include "draw.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace ma::ui {

struct RunOptions {
    double exit_after = 0;      // s; 0 = run until quit
    std::string shot_path;      // save a screenshot here...
    double shot_after = 0;      // ...this many seconds after start
    // Test aid: timed input, comma-separated "t:key", "t:shift+key" or
    // "t:click:x,y" (x,y normalised in the current camera picture).
    std::string script;
};

class App {
public:
    App(const UiConfig &ui, Backend &backend, std::string screenshot_dir);
    ~App();

    bool init(std::string &err);
    void run(const std::atomic<bool> &stop, const RunOptions &opt);

private:
    struct View {
        size_t idx = 0;               // camera index in the backend
        SDL_Texture *tex = nullptr;
        int tw = 0, th = 0, tfmt = -1, tcs = -1;
        uint64_t seq = 0;
        std::shared_ptr<const SceneState> scene;
        SDL_Texture *mask_tex = nullptr;
        const void *mask_src = nullptr;
        SDL_Texture *heat_tex = nullptr;
        double heat_requested = -1e9;
        SDL_FRect cell{}, video{};    // layout of the current frame
    };

    struct Editor {
        bool active = false;
        std::vector<TableZone> zones;  // working copy of the edited camera
        std::vector<Point> drawing;    // polygon being drawn (normalised)
        int selected = -1;
        enum class Drag { None, Vertex, Move } drag = Drag::None;
        int drag_vertex = -1;
        Point drag_last{};
        bool modified = false;
        bool renaming = false;
        std::string name_buf;
        ZoneKind draw_kind = ZoneKind::Table;  // kind of the next polygon drawn
        std::vector<Polygon> suggestions;      // auto-suggested tables awaiting review
        int sel_suggestion = -1;
        bool waiting_suggestions = false;
    };

    enum class Confirm { None, Reset, Reference, ClearUniform };

    // sdl_app.cpp
    void layout(float w, float h);
    void upload_frame(View &v);
    void upload_mask(View &v);
    void update_heat(View &v, double now);
    void handle_event(const SDL_Event &e, bool &quit);
    void handle_key(const SDL_KeyboardEvent &k, bool &quit);
    void save_screenshot(const std::string &path);
    void toast(const std::string &msg, double secs = 3.0);
    bool deny_read_only();
    void acknowledge_alerts();
    View &current() { return views_[cur_]; }
    const CameraInfo &cam(const View &v) const { return backend_.cameras()[v.idx]; }

    // overlay.cpp
    void draw_view(View &v, double now);
    void draw_tables(View &v, double now);
    void draw_tracks(View &v, double now);
    void draw_hud(float w, float h);
    void draw_alerts(float w, float h);
    void draw_help(float w, float h);

    // zone_editor.cpp
    void editor_enter();
    void editor_leave();
    void editor_commit();
    void editor_draw(View &v);
    bool editor_mouse_down(View &v, float x, float y, int button);
    void editor_mouse_move(View &v, float x, float y);
    void editor_mouse_up();
    bool editor_key(const SDL_KeyboardEvent &k);
    void editor_text(const char *text);
    void editor_close_polygon();
    void editor_accept_suggestion(int i);

    SDL_FPoint to_screen(const View &v, Point p) const {
        return {v.video.x + p.x * v.video.w, v.video.y + p.y * v.video.h};
    }
    Point to_norm(const View &v, float x, float y) const {
        return {(x - v.video.x) / v.video.w, (y - v.video.y) / v.video.h};
    }

    UiConfig ui_;
    Backend &backend_;
    std::string shot_dir_;
    std::vector<View> views_;
    size_t cur_ = 0;
    bool grid_ = false;
    bool show_mask_ = false;
    bool show_help_ = false;
    bool show_tracks_ = true;

    // Heatmap overlay (key M cycles off/guests/staff/all, Shift+M the window).
    int heat_mode_ = 0;  // 0 off, 1 guests, 2 staff, 3 all
    HeatWindow heat_window_ = HeatWindow::Hour;

    // View-mode table selection (for operator reset) and pending Y/N prompt.
    std::string selected_table_;
    Confirm confirm_ = Confirm::None;
    bool sampling_uniform_ = false;  // next click samples the staff uniform colour

    std::vector<Alert> alerts_;
    double alerts_polled_ = -1e9;

    Editor ed_;
    std::string toast_;
    double toast_until_ = 0;
    double render_fps_ = 0;

    SDL_Window *win_ = nullptr;
    SDL_Renderer *ren_ = nullptr;
    TTF_Font *font_ = nullptr, *small_ = nullptr;
    std::unique_ptr<Draw> draw_;
};

} // namespace ma::ui
