// SPDX-License-Identifier: BSD-2-Clause
#include "event_bus.h"

#include <pthread_np.h>

namespace ma {

void EventBus::start() {
    thread_ = std::thread([this] {
        pthread_set_name_np(pthread_self(), "ma-events");
        run();
    });
}

void EventBus::stop() {
    {
        std::lock_guard lk(mu_);
        if (stopping_)
            return;
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable())
        thread_.join();
}

void EventBus::post(Event e) {
    {
        std::lock_guard lk(mu_);
        queue_.push_back(std::move(e));
    }
    cv_.notify_one();
}

void EventBus::run() {
    std::vector<Event> batch;
    for (;;) {
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [&] { return stopping_ || !queue_.empty(); });
            if (queue_.empty() && stopping_)
                return;
            batch.swap(queue_);
        }
        for (auto *s : sinks_)
            s->consume(batch);
        batch.clear();
    }
}

} // namespace ma
