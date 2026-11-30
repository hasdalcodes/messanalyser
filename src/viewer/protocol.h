// SPDX-License-Identifier: BSD-2-Clause
// Service <-> messanalyser-view protocol over a UNIX stream socket.
//
// Every message: 8-byte header {uint32 payload length, uint16 type,
// uint16 camera index} followed by the payload (JSON unless noted). A SHM
// message carries a shared-memory file descriptor (SCM_RIGHTS) with it.
//
// Service -> viewer:
//   HELLO    {"version":1,"role":"rw"|"ro","cameras":[{"id","name"}...]}
//   SHM      fd + {"slots","slot_size","width","height"}   (video frames, see frame_shm.h)
//   SCENE    scene JSON (encode_scene)
//   MASK     binary: uint32 w, uint32 h, w*h bytes (detector mask, if requested)
//   STATUS   [{"status","fps","connected"}...]  (all cameras, ~1 Hz)
//   ZONES    zones JSON of one camera (on connect and after every change)
//   ALERTS   active alerts JSON (~1 Hz)
//   HEAT     binary: uint32 w, uint32 h, w*h*4 RGBA
//   SUGGEST  [[[x,y]...]...] polygons
//   MSG      {"text"}
// Viewer -> service:
//   SUBSCRIBE {"mask":bool}
//   CMD       {"cmd":"reset","table"} | {"cmd":"reference"} | {"cmd":"uniform","x","y"} |
//             {"cmd":"clear_uniform"} | {"cmd":"ack","id"} | {"cmd":"heat","group","window"} |
//             {"cmd":"suggest"} | {"cmd":"set_zones","zones":[...]}
#pragma once

#include "../scene/alerts.h"
#include "../scene/scene_state.h"
#include "../scene/zone.h"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

struct ucl_object_s;

namespace ma::view {

constexpr int kVersion = 1;
constexpr uint32_t kMaxPayload = 64u << 20;

enum class Msg : uint16_t {
    Hello = 1, Shm, Scene, Mask, Status, Zones, Alerts, Heat, Suggest, Text,
    Subscribe = 100, Cmd,
};

struct Header {
    uint32_t len;
    uint16_t type;
    uint16_t cam;
};
static_assert(sizeof(Header) == 8);

// Outgoing bytes (+ optional fd) queued on a non-blocking socket.
struct OutQueue {
    struct Item {
        std::string bytes;
        int fd = -1;   // sent with the first byte via SCM_RIGHTS (and then closed)
        size_t off = 0;
    };
    std::deque<Item> items;
    size_t bytes = 0;

    void push(Msg type, uint16_t cam, const void *data, size_t len, int fd = -1);
    void push(Msg type, uint16_t cam, const std::string &s, int fd = -1) { push(type, cam, s.data(), s.size(), fd); }
    // Writes as much as possible. false on a fatal socket error.
    bool flush(int sock);
    bool empty() const { return items.empty(); }
    ~OutQueue();
};

// Incoming byte stream + received fds -> complete messages.
struct InBuffer {
    std::string data;
    std::deque<int> fds;
    // Reads what is available (recvmsg, collecting fds). false on EOF/error.
    bool fill(int sock);
    // Next complete message; payload copied out. false if none (yet).
    bool next(Header &h, std::string &payload);
    ~InBuffer();
};

// JSON codecs (encoding with JsonWriter, decoding with libucl).
std::string encode_scene(const SceneState &s);
bool decode_scene(const std::string &json, SceneState &out);
std::string encode_zones(const std::vector<TableZone> &zones);
bool decode_zones(const std::string &json, std::vector<TableZone> &out);
std::string encode_alerts(const std::vector<Alert> &alerts);
bool decode_alerts(const std::string &json, std::vector<Alert> &out);
std::string encode_polygons(const std::vector<Polygon> &p);
bool decode_polygons(const std::string &json, std::vector<Polygon> &out);

// Small libucl helpers for message handling.
struct Json {
    ucl_object_s *root = nullptr;
    explicit Json(const std::string &text);
    ~Json();
    Json(const Json &) = delete;
    Json &operator=(const Json &) = delete;
    bool ok() const { return root != nullptr; }
    std::string str(const char *key, const std::string &def = {}) const;
    double num(const char *key, double def = 0) const;
    bool flag(const char *key, bool def = false) const;
};

} // namespace ma::view
