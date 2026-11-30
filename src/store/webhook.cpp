// SPDX-License-Identifier: BSD-2-Clause
#include "webhook.h"

#include "../core/clock.h"
#include "../core/log.h"
#include "../scene/alerts.h"
#include "../web/json.h"

#include <curl/curl.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <pthread_np.h>
#include <unistd.h>

namespace ma {

namespace {
constexpr size_t kMaxQueue = 200;

size_t discard(char *, size_t size, size_t n, void *) { return size * n; }
} // namespace

WebhookSender::WebhookSender(const WebhookConfig &cfg) : cfg_(cfg) {}

WebhookSender::~WebhookSender() { stop(); }

std::string WebhookSender::sign(const std::string &secret, const std::string &body) {
    unsigned char mac[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(EVP_sha256(), secret.data(), int(secret.size()),
         reinterpret_cast<const unsigned char *>(body.data()), body.size(), mac, &len);
    static const char hex[] = "0123456789abcdef";
    std::string out = "sha256=";
    for (unsigned i = 0; i < len; ++i) {
        out += hex[mac[i] >> 4];
        out += hex[mac[i] & 15];
    }
    return out;
}

void WebhookSender::start() {
    if (cfg_.url.empty())
        return;
    curl_global_init(CURL_GLOBAL_DEFAULT);
    thread_ = std::thread([this] {
        pthread_set_name_np(pthread_self(), "ma-webhook");
        run();
    });
}

void WebhookSender::stop() {
    {
        std::lock_guard lk(mu_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
        curl_global_cleanup();
    }
}

void WebhookSender::send_alert(const char *what, const Alert &a) {
    if (cfg_.url.empty())
        return;
    char host[256] = "";
    gethostname(host, sizeof host - 1);
    JsonWriter j;
    j.begin_object()
        .kv("event", std::string("alert_") + what)
        .kv("ts", wall_ms())
        .kv("host", host)
        .key("alert")
        .begin_object()
        .kv("id", int64_t(a.id))
        .kv("type", to_string(a.type))
        .kv("camera", a.camera)
        .kv("table", a.table)
        .kv("message", a.message)
        .kv("raised_ms", a.raised_ms)
        .end_object()
        .end_object();
    std::lock_guard lk(mu_);
    if (q_.size() >= kMaxQueue) {
        LOGW("webhook: queue full, dropping alert %llu", (unsigned long long)a.id);
        return;
    }
    q_.push_back(j.take());
    cv_.notify_one();
}

bool WebhookSender::post(const std::string &body, std::string &err) {
    CURL *c = curl_easy_init();
    if (!c)
        return err = "curl init failed", false;
    curl_slist *h = curl_slist_append(nullptr, "Content-Type: application/json");
    h = curl_slist_append(h, "User-Agent: messanalyser-webhook");
    if (!cfg_.secret.empty())
        h = curl_slist_append(h, ("X-Messanalyser-Signature: " + sign(cfg_.secret, body)).c_str());
    curl_easy_setopt(c, CURLOPT_URL, cfg_.url.c_str());
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, long(body.size()));
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, long(cfg_.timeout_s * 1000));
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, discard);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "http,https");
    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(h);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK)
        return err = curl_easy_strerror(rc), false;
    if (status < 200 || status >= 300)
        return err = "HTTP " + std::to_string(status), false;
    return true;
}

void WebhookSender::run() {
    for (;;) {
        std::string body;
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [&] { return stopping_ || !q_.empty(); });
            if (q_.empty())
                return;
            body = std::move(q_.front());
            q_.pop_front();
        }
        std::string err;
        for (int attempt = 0;; ++attempt) {
            if (post(body, err))
                break;
            if (attempt >= cfg_.retries) {
                LOGE("webhook: giving up after %d attempt(s): %s", attempt + 1, err.c_str());
                break;
            }
            LOGW("webhook: %s; retrying", err.c_str());
            std::unique_lock lk(mu_);
            if (cv_.wait_for(lk, std::chrono::seconds(1 << attempt), [&] { return stopping_; }))
                return;
        }
    }
}

} // namespace ma
