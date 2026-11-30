// SPDX-License-Identifier: BSD-2-Clause
// Alert webhook: HTTP POST of a JSON body via libcurl on its own thread, so
// analysis never waits on the network. With a secret, the body is signed:
//   X-Messanalyser-Signature: sha256=<hex HMAC-SHA256(secret, body)>
// Failed posts are retried with exponential backoff (1 s, 2 s, 4 s, ...).
#pragma once

#include "../core/config.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace ma {

struct Alert;

class WebhookSender {
public:
    explicit WebhookSender(const WebhookConfig &cfg);
    ~WebhookSender();

    void start();
    void stop();
    void send_alert(const char *what, const Alert &a);  // what: "raised" | "cleared"

    static std::string sign(const std::string &secret, const std::string &body);

private:
    void run();
    bool post(const std::string &body, std::string &err);

    WebhookConfig cfg_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::string> q_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace ma
