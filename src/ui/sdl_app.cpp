// SPDX-License-Identifier: BSD-2-Clause
#include "app.h"

#include "../core/clock.h"
#include "../core/log.h"

#include <cmath>
#include <ctime>

namespace ma::ui {

App::App(const UiConfig &ui, Backend &backend, std::string screenshot_dir)
    : ui_(ui), backend_(backend), shot_dir_(std::move(screenshot_dir)) {
    for (size_t i = 0; i < backend_.cameras().size(); ++i) {
        View v;
        v.idx = i;
        views_.push_back(std::move(v));
    }
}

App::~App() {
    for (auto &v : views_) {
        SDL_DestroyTexture(v.tex);
        SDL_DestroyTexture(v.mask_tex);
        SDL_DestroyTexture(v.heat_tex);
    }
    draw_.reset();
    if (small_)
        TTF_CloseFont(small_);
    if (font_)
        TTF_CloseFont(font_);
    if (ren_)
        SDL_DestroyRenderer(ren_);
    if (win_)
        SDL_DestroyWindow(win_);
    TTF_Quit();
    SDL_Quit();
}

bool App::init(std::string &err) {
    SDL_SetAppMetadata("messanalyser", "0.1", "org.messanalyser");
    if (!SDL_Init(SDL_INIT_VIDEO))
        return err = std::string("SDL_Init: ") + SDL_GetError(), false;
    if (!TTF_Init())
        return err = std::string("TTF_Init: ") + SDL_GetError(), false;

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
    if (ui_.fullscreen)
        flags |= SDL_WINDOW_FULLSCREEN;
    win_ = SDL_CreateWindow("messanalyser", ui_.width, ui_.height, flags);
    if (!win_)
        return err = std::string("SDL_CreateWindow: ") + SDL_GetError(), false;
    const char *driver = ui_.renderer == "auto" ? nullptr : ui_.renderer.c_str();
    ren_ = SDL_CreateRenderer(win_, driver);
    if (!ren_)
        return err = "SDL_CreateRenderer(" + ui_.renderer + "): " + SDL_GetError(), false;
    if (!SDL_SetRenderVSync(ren_, 1))
        LOGD("vsync not available; frame rate is capped by a timer");
    LOGI("ui: renderer %s", SDL_GetRendererName(ren_));

    font_ = TTF_OpenFont(ui_.font.c_str(), ui_.font_size);
    small_ = TTF_OpenFont(ui_.font.c_str(), std::max(8.f, ui_.font_size - 2.f));
    if (!font_ || !small_)
        return err = "font " + ui_.font + ": " + SDL_GetError(), false;
    draw_ = std::make_unique<Draw>(ren_, font_, small_);
    return true;
}

void App::toast(const std::string &msg, double secs) {
    toast_ = msg;
    toast_until_ = mono_now() + secs;
}

bool App::deny_read_only() {
    if (!backend_.read_only())
        return false;
    toast("Read-only viewer: ask an operator (group messanalyser) for this", 3);
    return true;
}

void App::layout(float w, float h) {
    for (auto &v : views_)
        v.cell = v.video = {0, 0, 0, 0};
    if (views_.empty())
        return;
    std::vector<View *> shown;
    if (grid_ && !ed_.active)
        for (auto &v : views_)
            shown.push_back(&v);
    else
        shown.push_back(&current());

    int n = int(shown.size());
    int cols = int(std::ceil(std::sqrt(double(n))));
    int rows = (n + cols - 1) / cols;
    float cw = w / cols, ch = h / rows;
    for (int i = 0; i < n; ++i) {
        View &v = *shown[i];
        v.cell = {(i % cols) * cw, (i / cols) * ch, cw, ch};
        // Letterbox the video into the cell, keeping its aspect ratio.
        float aspect = v.tw > 0 ? float(v.tw) / v.th : 16.f / 9.f;
        float vw = cw, vh = cw / aspect;
        if (vh > ch) {
            vh = ch;
            vw = ch * aspect;
        }
        v.video = {v.cell.x + (cw - vw) / 2, v.cell.y + (ch - vh) / 2, vw, vh};
    }
}

void App::upload_frame(View &v) {
    FrameRef f;
    uint64_t prev = v.seq;
    if (!backend_.frame(v.idx, v.seq, f))
        return;
    const int fmt = f.nv12 ? SDL_PIXELFORMAT_NV12 : SDL_PIXELFORMAT_IYUV;
    if (!v.tex || v.tw != f.width || v.th != f.height || v.tfmt != fmt || v.tcs != f.colorspace) {
        SDL_DestroyTexture(v.tex);
        SDL_PropertiesID p = SDL_CreateProperties();
        SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, fmt);
        SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
        SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, f.width);
        SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, f.height);
        SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, f.colorspace);
        v.tex = SDL_CreateTextureWithProperties(ren_, p);
        SDL_DestroyProperties(p);
        if (!v.tex)  // renderer without that colorspace: fall back to the default
            v.tex = SDL_CreateTexture(ren_, SDL_PixelFormat(fmt), SDL_TEXTUREACCESS_STREAMING, f.width, f.height);
        v.tw = f.width;
        v.th = f.height;
        v.tfmt = fmt;
        v.tcs = f.colorspace;
        if (!v.tex) {
            LOGE("ui: texture %dx%d: %s", f.width, f.height, SDL_GetError());
            return;
        }
    }
    if (f.nv12)
        SDL_UpdateNVTexture(v.tex, nullptr, f.planes[0], f.pitches[0], f.planes[1], f.pitches[1]);
    else
        SDL_UpdateYUVTexture(v.tex, nullptr, f.planes[0], f.pitches[0], f.planes[1], f.pitches[1],
                             f.planes[2], f.pitches[2]);
    // Shared memory: if the writer overwrote the slot during the upload, take
    // the next frame again instead of keeping a torn one.
    if (!backend_.frame_still_valid(v.idx, f))
        v.seq = prev;
}

void App::upload_mask(View &v) {
    if (!v.scene || v.scene->fg_mask.empty())
        return;
    const cv::Mat &m = v.scene->fg_mask;
    if (v.mask_src == m.data && v.mask_tex)
        return;
    float tw = 0, th = 0;
    if (v.mask_tex)
        SDL_GetTextureSize(v.mask_tex, &tw, &th);
    if (!v.mask_tex || int(tw) != m.cols || int(th) != m.rows) {
        SDL_DestroyTexture(v.mask_tex);
        v.mask_tex = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, m.cols, m.rows);
        if (!v.mask_tex)
            return;
        SDL_SetTextureBlendMode(v.mask_tex, SDL_BLENDMODE_BLEND);
    }
    void *pixels;
    int pitch;
    if (!SDL_LockTexture(v.mask_tex, nullptr, &pixels, &pitch))
        return;
    for (int y = 0; y < m.rows; ++y) {
        const uint8_t *s = m.ptr<uint8_t>(y);
        uint32_t *d = reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(pixels) + y * pitch);
        for (int x = 0; x < m.cols; ++x)
            d[x] = s[x] ? 0x803030FFu : 0u;  // RGBA32 bytes R,G,B,A => 0xAABBGGRR
    }
    SDL_UnlockTexture(v.mask_tex);
    v.mask_src = m.data;
}

void App::update_heat(View &v, double now) {
    if (heat_mode_ == 0)
        return;
    if (auto img = backend_.take_heatmap(v.idx)) {
        float tw = 0, th = 0;
        if (v.heat_tex)
            SDL_GetTextureSize(v.heat_tex, &tw, &th);
        if (!v.heat_tex || int(tw) != img->w || int(th) != img->h) {
            SDL_DestroyTexture(v.heat_tex);
            v.heat_tex = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, img->w, img->h);
            if (v.heat_tex)
                SDL_SetTextureBlendMode(v.heat_tex, SDL_BLENDMODE_BLEND);
        }
        if (v.heat_tex)
            SDL_UpdateTexture(v.heat_tex, nullptr, img->rgba.data(), img->w * 4);
    }
    // Heatmaps change slowly: refresh every 2 s for visible views.
    if (v.cell.w > 0 && now - v.heat_requested > 2.0) {
        v.heat_requested = now;
        HeatGroup g = heat_mode_ == 1 ? HeatGroup::Guests : heat_mode_ == 2 ? HeatGroup::Staff : HeatGroup::All;
        backend_.request_heatmap(v.idx, g, heat_window_);
    }
}

void App::save_screenshot(const std::string &path) {
    SDL_Surface *s = SDL_RenderReadPixels(ren_, nullptr);
    if (!s) {
        LOGE("screenshot: %s", SDL_GetError());
        return;
    }
    if (SDL_SavePNG(s, path.c_str()))
        LOGI("screenshot saved: %s", path.c_str());
    else
        LOGE("screenshot %s: %s", path.c_str(), SDL_GetError());
    SDL_DestroySurface(s);
}

void App::acknowledge_alerts() {
    if (deny_read_only())
        return;
    // The selected table's alerts, or all unacknowledged alerts of this camera.
    const std::string &id = cam(current()).id;
    int n = 0;
    for (auto &a : alerts_) {
        if (a.acked || a.camera != id || (!selected_table_.empty() && a.table != selected_table_))
            continue;
        backend_.acknowledge(a.id);
        ++n;
    }
    alerts_polled_ = -1e9;  // refresh soon
    toast(n ? std::to_string(n) + " alert(s) acknowledged" : "No unacknowledged alerts here", 2);
}

void App::handle_key(const SDL_KeyboardEvent &k, bool &quit) {
    if (ed_.active) {
        if (editor_key(k))
            return;
    }
    if (confirm_ != Confirm::None) {
        Confirm c = confirm_;
        confirm_ = Confirm::None;
        if (k.key != SDLK_Y)
            toast("Cancelled", 1.5);
        else if (c == Confirm::Reset && !selected_table_.empty())
            backend_.reset_table(cur_, selected_table_);
        else if (c == Confirm::Reference) {
            backend_.capture_reference(cur_);
            toast("Capturing empty-room reference...", 5);
        } else if (c == Confirm::ClearUniform)
            backend_.clear_uniform(cur_);
        return;
    }
    switch (k.key) {
    case SDLK_Q:
        quit = true;
        break;
    case SDLK_ESCAPE:
        if (show_help_)
            show_help_ = false;
        else if (!selected_table_.empty())
            selected_table_.clear();
        else
            quit = true;
        break;
    case SDLK_TAB:
        if (!views_.empty()) {
            cur_ = (cur_ + ((k.mod & SDL_KMOD_SHIFT) ? views_.size() - 1 : 1)) % views_.size();
            selected_table_.clear();
        }
        break;
    case SDLK_G:
        grid_ = !grid_;
        break;
    case SDLK_E:
        if (!deny_read_only())
            editor_enter();
        break;
    case SDLK_D:
        show_mask_ = !show_mask_;
        backend_.want_mask(show_mask_);
        toast(show_mask_ ? "Detector mask: on" : "Detector mask: off", 1.5);
        break;
    case SDLK_T:
        show_tracks_ = !show_tracks_;
        break;
    case SDLK_M:
        if (k.mod & SDL_KMOD_SHIFT) {
            heat_window_ = heat_window_ == HeatWindow::Hour ? HeatWindow::Today : HeatWindow::Hour;
        } else {
            heat_mode_ = (heat_mode_ + 1) % 4;
        }
        for (auto &v : views_)
            v.heat_requested = -1e9;  // refresh now
        toast(heat_mode_ == 0 ? "Heatmap: off"
                              : std::string("Heatmap: ") + (heat_mode_ == 1 ? "guests" : heat_mode_ == 2 ? "staff" : "everyone") +
                                    (heat_window_ == HeatWindow::Hour ? ", last hour" : ", today") + "  (Shift+M: window)",
              2.5);
        break;
    case SDLK_K:
        acknowledge_alerts();
        break;
    case SDLK_H:
    case SDLK_F1:
        show_help_ = !show_help_;
        break;
    case SDLK_F:
        SDL_SetWindowFullscreen(win_, !(SDL_GetWindowFlags(win_) & SDL_WINDOW_FULLSCREEN));
        break;
    case SDLK_R:
        if (deny_read_only())
            break;
        if (selected_table_.empty()) {
            toast("Click a table first, then press R to reset its session");
        } else {
            confirm_ = Confirm::Reset;
            toast("Reset session of " + selected_table_ + "? Press Y to confirm", 10);
        }
        break;
    case SDLK_U:
        if (deny_read_only())
            break;
        if (k.mod & SDL_KMOD_SHIFT) {
            confirm_ = Confirm::ClearUniform;
            toast("Forget the learned staff uniform colour for " + cam(current()).name + "? Press Y to confirm", 10);
        } else {
            sampling_uniform_ = !sampling_uniform_;
            toast(sampling_uniform_ ? "Click on a staff member's shirt to learn the uniform colour"
                                    : "Uniform sampling cancelled",
                  sampling_uniform_ ? 15 : 1.5);
        }
        break;
    case SDLK_B:
        if (deny_read_only())
            break;
        confirm_ = Confirm::Reference;
        toast("Capture empty-room reference for " + cam(current()).name +
                  "? The room must be EMPTY. Press Y to confirm",
              15);
        break;
    case SDLK_F12: {
        char name[64];
        time_t now = time(nullptr);
        strftime(name, sizeof name, "/screenshot-%Y%m%d-%H%M%S.png", localtime(&now));
        save_screenshot(shot_dir_ + name);
        toast("Screenshot saved to " + shot_dir_ + name);
        break;
    }
    default:
        if (k.key >= SDLK_1 && k.key <= SDLK_9) {
            size_t i = size_t(k.key - SDLK_1);
            if (i < views_.size()) {
                cur_ = i;
                grid_ = false;
                selected_table_.clear();
            }
        }
        break;
    }
}

void App::handle_event(const SDL_Event &ev, bool &quit) {
    SDL_Event e = ev;
    SDL_ConvertEventToRenderCoordinates(ren_, &e);
    switch (e.type) {
    case SDL_EVENT_QUIT:
        quit = true;
        break;
    case SDL_EVENT_KEY_DOWN:
        handle_key(e.key, quit);
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (ed_.active)
            editor_text(e.text.text);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        float x = e.button.x, y = e.button.y;
        // Find the view under the cursor.
        for (size_t i = 0; i < views_.size(); ++i) {
            View &v = views_[i];
            const SDL_FRect &r = v.video;
            if (r.w <= 0 || x < r.x || y < r.y || x > r.x + r.w || y > r.y + r.h)
                continue;
            if (ed_.active) {
                editor_mouse_down(v, x, y, e.button.button);
                break;
            }
            if (grid_ && e.button.clicks == 2) {  // double-click a cell: focus it
                cur_ = i;
                grid_ = false;
                break;
            }
            if (sampling_uniform_ && e.button.button == SDL_BUTTON_LEFT) {
                cur_ = i;
                sampling_uniform_ = false;
                backend_.sample_uniform(v.idx, to_norm(v, x, y));
                break;
            }
            // View mode: select the table under the cursor.
            cur_ = i;
            selected_table_.clear();
            confirm_ = Confirm::None;
            if (v.scene) {
                Point p = to_norm(v, x, y);
                for (auto &t : v.scene->tables)
                    if (point_in_polygon(t.poly, p)) {
                        selected_table_ = t.id;
                        break;
                    }
            }
            break;
        }
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (ed_.active)
            editor_mouse_move(current(), e.motion.x, e.motion.y);
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (ed_.active && e.button.button == SDL_BUTTON_LEFT)
            editor_mouse_up();
        break;
    default:
        break;
    }
}


namespace {

// Parses and replays RunOptions::script (see app.h) by pushing SDL events.
struct ScriptStep {
    double t;
    std::string action;
};

std::vector<ScriptStep> parse_script(const std::string &s) {
    std::vector<ScriptStep> out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t colon = s.find(':', pos);
        if (colon == std::string::npos)
            break;
        double t = atof(s.substr(pos, colon - pos).c_str());
        // The action runs until the next ",<digits>:" (clicks contain a comma).
        size_t end = colon + 1;
        while (true) {
            size_t c = s.find(',', end);
            if (c == std::string::npos) {
                end = s.size();
                break;
            }
            size_t k = c + 1;
            while (k < s.size() && (isdigit(static_cast<unsigned char>(s[k])) || s[k] == '.'))
                ++k;
            if (k > c + 1 && k < s.size() && s[k] == ':') {
                end = c;
                break;
            }
            end = c + 1;
        }
        out.push_back({t, s.substr(colon + 1, end - colon - 1)});
        pos = end + 1;
    }
    return out;
}

void push_script_event(const std::string &action, const SDL_FRect &video, SDL_Window *win) {
    SDL_Event e{};
    if (action.rfind("click:", 0) == 0) {
        float x = 0, y = 0;
        sscanf(action.c_str() + 6, "%f,%f", &x, &y);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.windowID = SDL_GetWindowID(win);
        e.button.button = SDL_BUTTON_LEFT;
        e.button.clicks = 1;
        e.button.down = true;
        e.button.x = video.x + x * video.w;
        e.button.y = video.y + y * video.h;
        SDL_PushEvent(&e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.down = false;
        SDL_PushEvent(&e);
        return;
    }
    std::string key = action;
    SDL_Keymod mod = SDL_KMOD_NONE;
    if (key.rfind("shift+", 0) == 0) {
        mod = SDL_KMOD_LSHIFT;
        key = key.substr(6);
    }
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.windowID = SDL_GetWindowID(win);
    e.key.key = SDL_GetKeyFromName(key.c_str());
    e.key.mod = mod;
    e.key.down = true;
    SDL_PushEvent(&e);
}

} // namespace

void App::run(const std::atomic<bool> &stop, const RunOptions &opt) {
    const double start = mono_now();
    bool shot_done = opt.shot_path.empty();
    const auto script = parse_script(opt.script);
    size_t script_i = 0;
    double fps_t0 = start;
    int fps_n = 0;
    bool quit = false;

    while (!quit && !stop) {
        const double frame_start = mono_now();
        SDL_Event e;
        while (SDL_PollEvent(&e))
            handle_event(e, quit);

        backend_.pump();
        if (!backend_.alive()) {
            LOGE("ui: connection to the service lost");
            break;
        }
        for (auto &m : backend_.take_messages())
            toast(m, 3);

        const double now = mono_now();
        if (now - alerts_polled_ > 1.0) {
            alerts_ = backend_.alerts();
            alerts_polled_ = now;
        }
        for (auto &v : views_) {
            upload_frame(v);
            if (auto s = backend_.scene(v.idx))
                v.scene = std::move(s);
            if (show_mask_)
                upload_mask(v);
            update_heat(v, now);
        }
        if (ed_.active && ed_.waiting_suggestions) {
            if (auto s = backend_.take_suggestions(cur_)) {
                ed_.waiting_suggestions = false;
                ed_.suggestions = std::move(*s);
                ed_.sel_suggestion = -1;
                toast(ed_.suggestions.empty()
                          ? "No new tables to suggest yet (learning needs people seated for a while, or an empty-room reference)"
                          : std::to_string(ed_.suggestions.size()) +
                                " suggestion(s): click one, Enter to accept, Delete to dismiss, Shift+A to accept all",
                      6);
            }
        }

        int ow = 0, oh = 0;
        SDL_GetCurrentRenderOutputSize(ren_, &ow, &oh);
        layout(float(ow), float(oh));
        while (script_i < script.size() && now - start >= script[script_i].t && !views_.empty())
            push_script_event(script[script_i++].action, current().video, win_);

        SDL_SetRenderDrawColor(ren_, 16, 16, 20, 255);
        SDL_RenderClear(ren_);
        for (auto &v : views_)
            if (v.cell.w > 0)
                draw_view(v, now);
        if (ed_.active)
            editor_draw(current());
        draw_hud(float(ow), float(oh));
        draw_alerts(float(ow), float(oh));
        if (show_help_)
            draw_help(float(ow), float(oh));
        draw_->end_frame();

        if (!shot_done && now - start >= opt.shot_after) {
            save_screenshot(opt.shot_path);
            shot_done = true;
        }
        SDL_RenderPresent(ren_);

        ++fps_n;
        if (now - fps_t0 >= 1.0) {
            render_fps_ = fps_n / (now - fps_t0);
            fps_t0 = now;
            fps_n = 0;
        }
        if (opt.exit_after > 0 && now - start >= opt.exit_after)
            break;
        // Cap at ~60 Hz when vsync is unavailable (e.g. remote X11).
        double spent = mono_now() - frame_start;
        if (spent < 1.0 / 60)
            SDL_Delay(Uint32((1.0 / 60 - spent) * 1000));
    }
    if (ed_.active)
        editor_leave();
}

} // namespace ma::ui

