// SPDX-License-Identifier: BSD-2-Clause
// Small 2D drawing layer over SDL_Renderer: thick lines via geometry,
// translucent rectangles, and cached TTF text textures.
#pragma once

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ma::ui {

struct Color {
    uint8_t r, g, b, a = 255;
    Color with_alpha(uint8_t na) const { return {r, g, b, na}; }
};

class Draw {
public:
    Draw(SDL_Renderer *r, TTF_Font *font, TTF_Font *small);
    ~Draw();

    SDL_Renderer *renderer() const { return r_; }

    void rect_fill(const SDL_FRect &rc, Color c);
    void rect_outline(const SDL_FRect &rc, Color c, float w = 1.f);
    void line(SDL_FPoint a, SDL_FPoint b, Color c, float w);
    void polyline(const std::vector<SDL_FPoint> &pts, bool closed, Color c, float w);
    void handle(SDL_FPoint p, float half, Color c);  // square vertex handle

    SDL_FPoint text_size(const std::string &s, bool small = false);
    // Draws text with its top-left at (x, y); returns its size. If `bg` is set,
    // a padded background box is drawn first.
    SDL_FPoint text(const std::string &s, float x, float y, Color fg,
                    std::optional<Color> bg = std::nullopt, bool small = false, float pad = 3.f);

    // Call once per rendered frame: evicts text textures unused for a while.
    void end_frame();

private:
    struct Entry {
        SDL_Texture *tex = nullptr;
        float w = 0, h = 0;
        uint64_t used = 0;
    };
    Entry *get(const std::string &s, Color c, bool small);

    SDL_Renderer *r_;
    TTF_Font *font_, *small_;
    std::unordered_map<std::string, Entry> cache_;
    uint64_t frame_ = 0;
    std::vector<SDL_Vertex> verts_;
};

} // namespace ma::ui
