// SPDX-License-Identifier: BSD-2-Clause
// In-process backend: the window and the analysis share one process.
#pragma once

#include "../core/config.h"
#include "../scene/alerts.h"
#include "../scene/scene_engine.h"
#include "../scene/zone.h"
#include "../video/video_source.h"
#include "backend.h"

#include <map>

namespace ma::ui {

struct LocalCamera {
    const CameraConfig *cfg;
    VideoSource *src;
    SceneEngine *engine;
};

class LocalBackend final : public Backend {
public:
    LocalBackend(std::vector<LocalCamera> cams, ZoneStore &zones, AlertManager *alerts);

    void pump() override;
    const std::vector<CameraInfo> &cameras() const override { return info_; }
    bool frame(size_t cam, uint64_t &last, FrameRef &out) override;
    std::shared_ptr<const SceneState> scene(size_t cam) override;
    CameraStatus status(size_t cam) override;

    std::vector<TableZone> zones(size_t cam) override;
    void set_zones(size_t cam, const std::vector<TableZone> &zones) override;
    std::string zones_location() const override { return zones_.path(); }

    void reset_table(size_t cam, const std::string &table) override;
    void capture_reference(size_t cam) override;
    void sample_uniform(size_t cam, Point p) override;
    void clear_uniform(size_t cam) override;
    void acknowledge(uint64_t id) override;
    std::vector<Alert> alerts() override;

    void request_heatmap(size_t cam, HeatGroup g, HeatWindow w) override;
    std::optional<HeatImage> take_heatmap(size_t cam) override;
    void request_suggestions(size_t cam) override;
    std::optional<std::vector<Polygon>> take_suggestions(size_t cam) override;
    std::vector<std::string> take_messages() override;

private:
    std::vector<LocalCamera> cams_;
    std::vector<CameraInfo> info_;
    ZoneStore &zones_;
    AlertManager *alerts_;
    std::vector<std::string> msgs_;
    std::map<size_t, HeatImage> heat_;
    std::map<size_t, std::vector<Polygon>> suggestions_;
    std::vector<char> ref_pending_, uniform_pending_;
};

} // namespace ma::ui
