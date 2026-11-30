// SPDX-License-Identifier: BSD-2-Clause
#include "local_backend.h"

#include "../core/log.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <SDL3/SDL_pixels.h>

namespace ma::ui {

LocalBackend::LocalBackend(std::vector<LocalCamera> cams, ZoneStore &zones, AlertManager *alerts)
    : cams_(std::move(cams)), zones_(zones), alerts_(alerts) {
    for (auto &c : cams_)
        info_.push_back({c.cfg->id, c.cfg->name});
    ref_pending_.assign(cams_.size(), 0);
    uniform_pending_.assign(cams_.size(), 0);
}

void LocalBackend::pump() {
    for (size_t i = 0; i < cams_.size(); ++i) {
        if (ref_pending_[i]) {
            if (int r = cams_[i].engine->take_reference_result()) {
                ref_pending_[i] = 0;
                msgs_.push_back(r > 0 ? "Empty-room reference saved and in use"
                                      : "Saving the reference failed (see log)");
            }
        }
        if (uniform_pending_[i]) {
            if (int r = cams_[i].engine->take_uniform_result()) {
                uniform_pending_[i] = 0;
                msgs_.push_back(r > 0 ? "Staff uniform updated" : "Uniform update failed (see log)");
            }
        }
    }
}

bool LocalBackend::frame(size_t cam, uint64_t &last, FrameRef &out) {
    auto f = cams_[cam].src->frames().take_if_newer(last);
    if (!f)
        return false;
    const AVFrame *av = f->av;
    out = FrameRef{};
    out.width = av->width;
    out.height = av->height;
    out.nv12 = av->format == AV_PIX_FMT_NV12;
    out.colorspace = SDL_COLORSPACE_BT601_LIMITED;
    if (av->color_range == AVCOL_RANGE_JPEG || av->format == AV_PIX_FMT_YUVJ420P)
        out.colorspace = SDL_COLORSPACE_JPEG;
    else if (av->colorspace == AVCOL_SPC_BT709)
        out.colorspace = SDL_COLORSPACE_BT709_LIMITED;
    for (int i = 0; i < 3; ++i) {
        out.planes[i] = av->data[i];
        out.pitches[i] = av->linesize[i];
    }
    out.hold = f;  // keeps the AVFrame buffers alive during upload
    return true;
}

std::shared_ptr<const SceneState> LocalBackend::scene(size_t cam) { return cams_[cam].engine->scene().take(); }

CameraStatus LocalBackend::status(size_t cam) {
    return {cams_[cam].src->status(), cams_[cam].src->decode_fps(), cams_[cam].src->connected()};
}

std::vector<TableZone> LocalBackend::zones(size_t cam) { return zones_.get(cams_[cam].cfg->id); }

void LocalBackend::set_zones(size_t cam, const std::vector<TableZone> &z) {
    zones_.set(cams_[cam].cfg->id, z);
    std::string err;
    if (!zones_.save(err)) {
        LOGE("zones: %s", err.c_str());
        msgs_.push_back("Saving zones failed: " + err);
    }
}

void LocalBackend::reset_table(size_t cam, const std::string &table) {
    cams_[cam].engine->reset_table(table);
    msgs_.push_back("Session of " + table + " reset");
}

void LocalBackend::capture_reference(size_t cam) {
    cams_[cam].engine->capture_reference();
    ref_pending_[cam] = 1;
}

void LocalBackend::sample_uniform(size_t cam, Point p) {
    cams_[cam].engine->sample_uniform(p);
    uniform_pending_[cam] = 1;
}

void LocalBackend::clear_uniform(size_t cam) {
    cams_[cam].engine->clear_uniform();
    uniform_pending_[cam] = 1;
}

void LocalBackend::acknowledge(uint64_t id) {
    if (alerts_ && alerts_->acknowledge(id, "local window"))
        msgs_.push_back("Alert acknowledged");
}

std::vector<Alert> LocalBackend::alerts() { return alerts_ ? alerts_->active() : std::vector<Alert>{}; }

void LocalBackend::request_heatmap(size_t cam, HeatGroup g, HeatWindow w) {
    cv::Mat img = Heatmap::render(cams_[cam].engine->heatmap().grid(g, w), 320, 180);
    HeatImage h;
    h.w = img.cols;
    h.h = img.rows;
    h.rgba.assign(img.data, img.data + img.total() * 4);
    heat_[cam] = std::move(h);
}

std::optional<HeatImage> LocalBackend::take_heatmap(size_t cam) {
    auto it = heat_.find(cam);
    if (it == heat_.end())
        return std::nullopt;
    HeatImage h = std::move(it->second);
    heat_.erase(it);
    return h;
}

void LocalBackend::request_suggestions(size_t cam) { suggestions_[cam] = cams_[cam].engine->suggest_tables(); }

std::optional<std::vector<Polygon>> LocalBackend::take_suggestions(size_t cam) {
    auto it = suggestions_.find(cam);
    if (it == suggestions_.end())
        return std::nullopt;
    auto s = std::move(it->second);
    suggestions_.erase(it);
    return s;
}

std::vector<std::string> LocalBackend::take_messages() {
    std::vector<std::string> out;
    out.swap(msgs_);
    return out;
}

} // namespace ma::ui
