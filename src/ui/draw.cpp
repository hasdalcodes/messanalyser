// SPDX-License-Identifier: BSD-2-Clause
#include "draw.h"

#include <cmath>

namespace ma::ui {

namespace {

SDL_FColor fc(Color c) { return {c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f}; }

} // namespace

Draw::Draw(SDL_Renderer *r, TTF_Font *font, TTF_Font *small) : r_(r), font_(font), small_(small) {
    SDL_SetRenderDrawBlendMode(r_, SDL_BLENDMODE_BLEND);
}

Draw::~Draw() {
    for (auto &[k, e] : cache_)
        SDL_DestroyTexture(e.tex);
}

void Draw::rect_fill(const SDL_FRect &rc, Color c) {
    SDL_SetRenderDrawColor(r_, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(r_, &rc);
}

void Draw::rect_outline(const SDL_FRect &rc, Color c, float w) {
    if (w <= 1.f) {
        SDL_SetRenderDrawColor(r_, c.r, c.g, c.b, c.a);
        SDL_RenderRect(r_, &rc);
        return;
    }
    polyline({{rc.x, rc.y}, {rc.x + rc.w, rc.y}, {rc.x + rc.w, rc.y + rc.h}, {rc.x, rc.y + rc.h}},
             true, c, w);
}

void Draw::line(SDL_FPoint a, SDL_FPoint b, Color c, float w) {
    float dx = b.x - a.x, dy = b.y - a.y;
    float len = std::hypot(dx, dy);
    if (len < 1e-3f)
        return;
    // Perpendicular offset; quad = two triangles.
    float nx = -dy / len * w * 0.5f, ny = dx / len * w * 0.5f;
    SDL_FColor col = fc(c);
    SDL_Vertex v[4] = {{{a.x + nx, a.y + ny}, col, {0, 0}},
                       {{a.x - nx, a.y - ny}, col, {0, 0}},
                       {{b.x - nx, b.y - ny}, col, {0, 0}},
                       {{b.x + nx, b.y + ny}, col, {0, 0}}};
    static const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(r_, nullptr, v, 4, idx, 6);
}

void Draw::polyline(const std::vector<SDL_FPoint> &pts, bool closed, Color c, float w) {
    const size_t n = pts.size();
    if (n < 2)
        return;
    for (size_t i = 0; i + 1 < n; ++i)
        line(pts[i], pts[i + 1], c, w);
    if (closed && n > 2)
        line(pts[n - 1], pts[0], c, w);
}

void Draw::handle(SDL_FPoint p, float half, Color c) {
    rect_fill({p.x - half, p.y - half, half * 2, half * 2}, c);
    rect_outline({p.x - half, p.y - half, half * 2, half * 2}, {0, 0, 0, 220});
}

Draw::Entry *Draw::get(const std::string &s, Color c, bool small) {
    std::string key = s;
    key.push_back('\0');
    key.append(reinterpret_cast<const char *>(&c), sizeof c);
    key.push_back(small ? 's' : 'n');
    auto it = cache_.find(key);
    if (it != cache_.end()) {
        it->second.used = frame_;
        return &it->second;
    }
    TTF_Font *f = small ? small_ : font_;
    SDL_Surface *surf = TTF_RenderText_Blended(f, s.c_str(), s.size(), {c.r, c.g, c.b, c.a});
    if (!surf)
        return nullptr;
    Entry e;
    e.tex = SDL_CreateTextureFromSurface(r_, surf);
    e.w = float(surf->w);
    e.h = float(surf->h);
    e.used = frame_;
    SDL_DestroySurface(surf);
    if (!e.tex)
        return nullptr;
    return &(cache_[key] = e);
}

SDL_FPoint Draw::text_size(const std::string &s, bool small) {
    int w = 0, h = 0;
    TTF_GetStringSize(small ? small_ : font_, s.c_str(), s.size(), &w, &h);
    return {float(w), float(h)};
}

SDL_FPoint Draw::text(const std::string &s, float x, float y, Color fg, std::optional<Color> bg,
                      bool small, float pad) {
    if (s.empty())
        return {0, 0};
    Entry *e = get(s, fg, small);
    if (!e)
        return {0, 0};
    if (bg)
        rect_fill({x - pad, y - pad, e->w + 2 * pad, e->h + 2 * pad}, *bg);
    SDL_FRect dst{std::floor(x), std::floor(y), e->w, e->h};
    SDL_RenderTexture(r_, e->tex, nullptr, &dst);
    return {e->w, e->h};
}

void Draw::end_frame() {
    ++frame_;
    if (frame_ % 120)
        return;
    for (auto it = cache_.begin(); it != cache_.end();) {
        if (frame_ - it->second.used > 120) {
            SDL_DestroyTexture(it->second.tex);
            it = cache_.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace ma::ui
