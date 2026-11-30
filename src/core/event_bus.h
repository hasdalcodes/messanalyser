// SPDX-License-Identifier: BSD-2-Clause
// Asynchronous event bus. Producers (analysis threads) post events without
// blocking on I/O; one dispatcher thread hands batches to the sinks
// (SQLite, syslog, later: web clients, snapshots).
#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ma {

struct Event {
    int64_t ts_ms = 0;      // wall clock, epoch ms
    std::string camera;
    std::string table;      // empty for camera-level events
    std::string type;       // arrived, left, count_changed, staff_visit, cleaned, reset, ...
    int count = 0;
    double value = 0;       // duration / wait in seconds, depending on type
    std::string detail;     // free text / JSON
};

class EventSink {
public:
    virtual ~EventSink() = default;
    virtual void consume(const std::vector<Event> &batch) = 0;
};

class EventBus {
public:
    ~EventBus() { stop(); }
    void add_sink(EventSink *s) { sinks_.push_back(s); }  // before start()
    void start();
    void stop();  // drains remaining events
    void post(Event e);

private:
    void run();

    std::vector<EventSink *> sinks_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<Event> queue_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace ma
