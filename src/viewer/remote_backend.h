// SPDX-License-Identifier: BSD-2-Clause
// messanalyser-view's backend: talks to the service over its UNIX socket;
// video frames come from shared memory (zero copy into the texture upload).
#pragma once

#include "../ui/backend.h"
#include "frame_shm.h"
#include "protocol.h"

#include <map>
#include <memory>

namespace ma::view {

class RemoteBackend final : public ui::Backend {
public:
    ~RemoteBackend() override;
    // Connects and waits (up to `timeout_s`) for the service's HELLO.
    bool connect(const std::string &path, double timeout_s, std::string &err);

    void pump() override;
    bool alive() const override { return alive_; }
    bool read_only() const override { return read_only_; }
    const std::vector<ui::CameraInfo> &cameras() const override { return cams_; }

    bool frame(size_t cam, uint64_t &last, ui::FrameRef &out) override;
    bool frame_still_valid(size_t cam, const ui::FrameRef &f) const override;
    std::shared_ptr<const SceneState> scene(size_t cam) override;
    ui::CameraStatus status(size_t cam) override;
    void want_mask(bool on) override;

    std::vector<TableZone> zones(size_t cam) override;
    void set_zones(size_t cam, const std::vector<TableZone> &zones) override;
    std::string zones_location() const override { return "the service"; }

    void reset_table(size_t cam, const std::string &table) override;
    void capture_reference(size_t cam) override;
    void sample_uniform(size_t cam, Point p) override;
    void clear_uniform(size_t cam) override;
    void acknowledge(uint64_t id) override;
    std::vector<Alert> alerts() override { return alerts_; }

    void request_heatmap(size_t cam, HeatGroup g, HeatWindow w) override;
    std::optional<ui::HeatImage> take_heatmap(size_t cam) override;
    void request_suggestions(size_t cam) override;
    std::optional<std::vector<Polygon>> take_suggestions(size_t cam) override;
    std::vector<std::string> take_messages() override;

private:
    void on_message(const Header &h, const std::string &payload);
    void cmd(size_t cam, const std::string &json);
    void flush();

    int fd_ = -1;
    bool alive_ = false, read_only_ = true, hello_ = false;
    InBuffer in_;
    OutQueue out_;
    std::vector<ui::CameraInfo> cams_;
    std::vector<std::unique_ptr<ShmReader>> shm_;
    std::vector<std::shared_ptr<const SceneState>> scenes_;
    std::vector<cv::Mat> masks_;
    std::vector<ui::CameraStatus> status_;
    std::vector<std::vector<TableZone>> zones_;
    std::vector<Alert> alerts_;
    std::map<size_t, ui::HeatImage> heat_;
    std::map<size_t, std::vector<Polygon>> suggestions_;
    std::vector<std::string> msgs_;
    bool want_mask_ = false;
};

} // namespace ma::view
