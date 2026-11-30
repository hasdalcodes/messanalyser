// SPDX-License-Identifier: BSD-2-Clause
// What the SDL window needs from the analysis side. Two implementations:
//   LocalBackend   in-process (messanalyser with a window)
//   RemoteBackend  messanalyser-view talking to the service over a UNIX
//                  socket, video frames via shared memory
#pragma once

#include "../scene/alerts.h"
#include "../scene/heatmap.h"
#include "../scene/scene_state.h"
#include "../scene/zone.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ma::ui {

struct CameraInfo {
    std::string id, name;
};

struct CameraStatus {
    std::string status;
    double decode_fps = 0;
    bool connected = false;
};

// A decoded frame ready for texture upload. Planes stay valid while `hold`
// lives (local) or until frame_still_valid() says otherwise (shared memory).
struct FrameRef {
    int width = 0, height = 0;
    bool nv12 = false;
    int colorspace = 0;  // SDL_Colorspace
    const uint8_t *planes[3]{};
    int pitches[3]{};
    uint64_t token = 0;  // backend-specific (shm slot sequence)
    std::shared_ptr<const void> hold;
};

struct HeatImage {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
};

class Backend {
public:
    virtual ~Backend() = default;

    virtual void pump() {}                        // once per UI frame: I/O, results
    virtual bool alive() const { return true; }   // false: connection lost
    virtual bool read_only() const { return false; }
    virtual const std::vector<CameraInfo> &cameras() const = 0;

    // Video and analysis.
    virtual bool frame(size_t cam, uint64_t &last, FrameRef &out) = 0;  // true if newer than `last`
    virtual bool frame_still_valid(size_t cam, const FrameRef &f) const { return true; }
    virtual std::shared_ptr<const SceneState> scene(size_t cam) = 0;
    virtual CameraStatus status(size_t cam) = 0;
    virtual void want_mask(bool on) {}

    // Zones.
    virtual std::vector<TableZone> zones(size_t cam) = 0;
    virtual void set_zones(size_t cam, const std::vector<TableZone> &zones) = 0;
    virtual std::string zones_location() const = 0;

    // Commands (asynchronous; outcomes arrive via take_messages()).
    virtual void reset_table(size_t cam, const std::string &table) = 0;
    virtual void capture_reference(size_t cam) = 0;
    virtual void sample_uniform(size_t cam, Point p) = 0;
    virtual void clear_uniform(size_t cam) = 0;
    virtual void acknowledge(uint64_t alert_id) = 0;

    virtual std::vector<Alert> alerts() = 0;

    // Heatmap image and table suggestions (asynchronous request / take).
    virtual void request_heatmap(size_t cam, HeatGroup g, HeatWindow w) = 0;
    virtual std::optional<HeatImage> take_heatmap(size_t cam) = 0;
    virtual void request_suggestions(size_t cam) = 0;
    virtual std::optional<std::vector<Polygon>> take_suggestions(size_t cam) = 0;

    // Short user-facing outcomes ("Reference saved", errors).
    virtual std::vector<std::string> take_messages() = 0;
};

} // namespace ma::ui
