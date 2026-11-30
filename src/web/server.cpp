// SPDX-License-Identifier: BSD-2-Clause
#include "server.h"

#include "../core/clock.h"
#include "../core/log.h"
#include "json.h"

#include <libwebsockets.h>

#include <pthread_np.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <deque>

namespace ma {

namespace {

constexpr const char *kCookie = "__Host-ma_session";  // __Host-: Secure, Path=/, no Domain
constexpr size_t kMaxBody = 8 * 1024;
constexpr size_t kMaxWsQueue = 240;  // queued fMP4 fragments before a slow client is reset
constexpr int kTimerMs = 40;
constexpr int64_t kThrottleWindowMs = 10 * 60 * 1000, kThrottleBlockMs = 5 * 60 * 1000;
constexpr int kThrottleFails = 5;

// Security headers on every response we generate. media-src blob: is needed
// for Media Source Extensions; nothing is loaded from other origins.
const std::pair<const char *, const char *> kSecurityHeaders[] = {
    {"x-content-type-options:", "nosniff"},
    {"x-frame-options:", "DENY"},
    {"referrer-policy:", "no-referrer"},
    {"content-security-policy:",
     "default-src 'self'; img-src 'self' data: blob:; media-src 'self' blob:; "
     "connect-src 'self' wss:; style-src 'self'; script-src 'self'; frame-ancestors 'none'; "
     "base-uri 'none'; form-action 'self'"},
};

bool add_header(lws *wsi, const char *name, const std::string &value, unsigned char **p,
                unsigned char *end) {
    return lws_add_http_header_by_name(wsi, reinterpret_cast<const unsigned char *>(name),
                                       reinterpret_cast<const unsigned char *>(value.data()),
                                       int(value.size()), p, end) == 0;
}

bool add_security_headers(lws *wsi, unsigned char **p, unsigned char *end) {
    for (auto &[n, v] : kSecurityHeaders)
        if (!add_header(wsi, n, v, p, end))
            return false;
    return true;
}

std::string mime_for(const std::string &path) {
    auto dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot + 1);
    if (ext == "html") return "text/html; charset=utf-8";
    if (ext == "js") return "text/javascript; charset=utf-8";
    if (ext == "css") return "text/css; charset=utf-8";
    if (ext == "svg") return "image/svg+xml";
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "json") return "application/json";
    if (ext == "ico") return "image/x-icon";
    return "application/octet-stream";
}

std::string url_decode(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') {
            o += ' ';
        } else if (s[i] == '%' && i + 2 < s.size() && isxdigit(static_cast<unsigned char>(s[i + 1])) &&
                   isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            o += char(strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

// "a=1&b=x%20y" -> value of `key`
std::string form_value(const std::string &body, const std::string &key) {
    size_t pos = 0;
    while (pos <= body.size()) {
        size_t amp = body.find('&', pos);
        std::string part = body.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        size_t eq = part.find('=');
        if (eq != std::string::npos && url_decode(part.substr(0, eq)) == key)
            return url_decode(part.substr(eq + 1));
        if (amp == std::string::npos)
            break;
        pos = amp + 1;
    }
    return {};
}

std::vector<std::string> split(const std::string &s, char sep) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (true) {
        size_t n = s.find(sep, pos);
        std::string part = s.substr(pos, n == std::string::npos ? std::string::npos : n - pos);
        if (!part.empty())
            out.push_back(part);
        if (n == std::string::npos)
            break;
        pos = n + 1;
    }
    return out;
}

std::string random_token() {
    unsigned char b[32];
    arc4random_buf(b, sizeof b);
    static const char hex[] = "0123456789abcdef";
    std::string t;
    for (unsigned char c : b) {
        t += hex[c >> 4];
        t += hex[c & 15];
    }
    return t;
}

int64_t local_midnight_ms(const std::string &day) {
    struct tm tm {};
    time_t now = time(nullptr);
    if (day.empty() || !strptime(day.c_str(), "%Y-%m-%d", &tm))
        localtime_r(&now, &tm);
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    tm.tm_isdst = -1;
    return int64_t(mktime(&tm)) * 1000;
}

std::string urlarg(lws *wsi, const char *name) {
    char buf[256];
    int n = lws_get_urlarg_by_name_safe(wsi, name, buf, sizeof buf);
    return n >= 0 ? std::string(buf, size_t(n)) : std::string();
}

void lws_log(int level, const char *line) {
    std::string l = line;
    while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
        l.pop_back();
    if (level & LLL_ERR)
        LOGE("web: %s", l.c_str());
    else
        LOGW("web: %s", l.c_str());
}

// One message queued for a WebSocket connection.
struct WsMsg {
    std::shared_ptr<const std::vector<uint8_t>> data;
    bool binary;
};

std::shared_ptr<const std::vector<uint8_t>> text_msg(const std::string &s) {
    return std::make_shared<const std::vector<uint8_t>>(s.begin(), s.end());
}

} // namespace

struct WebServer::Conn {
    enum class Kind { Http, Response, Mjpeg, Meta, Fmp4 } kind = Kind::Http;
    // HTTP request
    std::string uri, body;
    int method = -1;
    bool body_too_big = false;
    bool post_handled = false;  // guard: answer a POST exactly once
    // Captured while the request headers are certainly available (they may
    // be gone by HTTP_BODY_COMPLETION).
    bool csrf_ok = false;
    std::string session_token;
    std::string resp;
    size_t resp_off = 0;
    // Authenticated user (WebSocket)
    std::string user;
    Role role = Role::Viewer;
    // MJPEG
    const WebCamera *cam = nullptr;
    uint64_t jpeg_seq = 0;
    std::vector<uint8_t> part;  // multipart chunk being sent
    size_t part_off = 0;
    // ma-meta
    std::vector<const WebCamera *> cams;
    std::map<std::string, uint64_t> scene_seq;
    bool tracks = true;
    // ma-fmp4
    bool attached = false;
    uint64_t gen = 0, frag_seq = 0;
    // pending WebSocket messages
    std::deque<WsMsg> out;
};

struct WebServer::Timer {
    lws_sorted_usec_list_t sul{};
    WebServer *self = nullptr;
    int64_t last_purge_ms = 0;
};

// ---- libwebsockets trampolines ---------------------------------------------

static int http_cb(lws *wsi, lws_callback_reasons reason, void *user, void *in, size_t len) {
    auto *self = static_cast<WebServer *>(lws_context_user(lws_get_context(wsi)));
    if (!self || !user)
        return lws_callback_http_dummy(wsi, reason, user, in, len);
    return self->on_http(wsi, int(reason), *static_cast<WebServer::Conn **>(user), in, len);
}

static int meta_cb(lws *wsi, lws_callback_reasons reason, void *user, void *in, size_t len) {
    auto *self = static_cast<WebServer *>(lws_context_user(lws_get_context(wsi)));
    if (!self || !user)
        return 0;
    return self->on_ws(wsi, int(reason), *static_cast<WebServer::Conn **>(user), in, len, false);
}

static int fmp4_cb(lws *wsi, lws_callback_reasons reason, void *user, void *in, size_t len) {
    auto *self = static_cast<WebServer *>(lws_context_user(lws_get_context(wsi)));
    if (!self || !user)
        return 0;
    return self->on_ws(wsi, int(reason), *static_cast<WebServer::Conn **>(user), in, len, true);
}

static const lws_protocols kProtocols[] = {
    {"http", http_cb, sizeof(WebServer::Conn *), 0, 0, nullptr, 0},
    {"ma-meta", meta_cb, sizeof(WebServer::Conn *), 4096, 1, nullptr, 0},
    {"ma-fmp4", fmp4_cb, sizeof(WebServer::Conn *), 4096, 2, nullptr, 0},
    LWS_PROTOCOL_LIST_TERM,
};

static void timer_cb(lws_sorted_usec_list_t *sul) {
    auto *t = lws_container_of(sul, WebServer::Timer, sul);
    t->self->on_timer();
}

// ---- lifecycle ----------------------------------------------------------------

WebServer::WebServer(const Config &cfg, std::vector<WebCamera> cams, AlertManager *alerts)
    : cfg_(cfg), cams_(std::move(cams)), alerts_(alerts), timer_(std::make_unique<Timer>()) {
    timer_->self = this;
}

WebServer::~WebServer() { stop(); }

bool WebServer::start(std::string &err) {
    if (!users_.open(cfg_.db_file, err) || !queries_.open(cfg_.db_file, err))
        return false;
    std::string users_err;
    if (users_.list(users_err).empty())
        LOGW("web: no users yet; create one with: messanalyser -c %s --add-user NAME --role operator",
             cfg_.path.c_str());

    char rp[PATH_MAX];
    if (!realpath(cfg_.web.www_dir.c_str(), rp)) {
        err = "web.www_dir " + cfg_.web.www_dir + ": " + strerror(errno);
        return false;
    }
    www_real_ = rp;
    if (realpath(cfg_.snapshots.dir.c_str(), rp))
        snap_real_ = rp;

    // "addr:port" or "[v6]:port"
    std::string host = cfg_.web.listen.substr(0, cfg_.web.listen.rfind(':'));
    int port = atoi(cfg_.web.listen.substr(cfg_.web.listen.rfind(':') + 1).c_str());
    if (host.size() > 2 && host.front() == '[' && host.back() == ']')
        host = host.substr(1, host.size() - 2);
    if (port <= 0 || port > 65535) {
        err = "web.listen: bad port";
        return false;
    }

    lws_set_log_level(LLL_ERR | LLL_WARN, lws_log);
    lws_context_creation_info info;
    memset(&info, 0, sizeof info);
    info.port = port;
    info.iface = host.empty() || host == "*" ? nullptr : host.c_str();
    info.protocols = kProtocols;
    info.ssl_cert_filepath = cfg_.web.cert.c_str();
    info.ssl_private_key_filepath = cfg_.web.key.c_str();
    info.options = LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT | LWS_SERVER_OPTION_VALIDATE_UTF8;
    info.user = this;
    info.vhost_name = "messanalyser";
    info.keepalive_timeout = 30;
    ctx_ = lws_create_context(&info);
    if (!ctx_) {
        err = "cannot start web server on " + cfg_.web.listen + " (address in use, or bad certificate?)";
        return false;
    }
    lws_sul_schedule(ctx_, 0, &timer_->sul, timer_cb, kTimerMs * LWS_US_PER_MS);
    thread_ = std::thread([this] {
        pthread_set_name_np(pthread_self(), "ma-web");
        run();
    });
    LOGI("web: listening on https://%s", cfg_.web.listen.c_str());
    return true;
}

void WebServer::stop() {
    if (!ctx_)
        return;
    stop_ = true;
    lws_cancel_service(ctx_);
    if (thread_.joinable())
        thread_.join();
    lws_context_destroy(ctx_);
    ctx_ = nullptr;
}

void WebServer::run() {
    while (!stop_)
        if (lws_service(ctx_, 0) < 0)
            break;
}

void WebServer::on_timer() {
    const int64_t now = wall_ms();
    for (lws *wsi : mjpeg_) {
        Conn *c = *static_cast<Conn **>(lws_wsi_user(wsi));
        if (c && c->cam && c->cam->mjpeg->jpeg().sequence() != c->jpeg_seq)
            lws_callback_on_writable(wsi);
    }
    for (lws *wsi : meta_) {
        Conn *c = *static_cast<Conn **>(lws_wsi_user(wsi));
        if (!c)
            continue;
        for (auto *cam : c->cams)
            if (cam->engine->scene().sequence() != c->scene_seq[cam->cfg->id]) {
                lws_callback_on_writable(wsi);
                break;
            }
    }
    for (lws *wsi : fmp4_) {
        Conn *c = *static_cast<Conn **>(lws_wsi_user(wsi));
        if (c && c->attached &&
            (c->cam->fmp4->generation() != c->gen || c->cam->fmp4->latest_seq() != c->frag_seq ||
             !c->out.empty()))
            lws_callback_on_writable(wsi);
    }
    if (now - timer_->last_purge_ms > 60000) {
        timer_->last_purge_ms = now;
        std::erase_if(sessions_, [&](const auto &kv) { return kv.second.expires_ms < now; });
        std::erase_if(throttle_, [&](const auto &kv) {
            return kv.second.blocked_until_ms < now && now - kv.second.first_ms > kThrottleWindowMs;
        });
    }
    if (!stop_)
        lws_sul_schedule(ctx_, 0, &timer_->sul, timer_cb, kTimerMs * LWS_US_PER_MS);
}

// ---- helpers ------------------------------------------------------------------

// CSRF defence for POSTs (together with the SameSite=Strict cookie):
// browsers send Origin, which must name this host; clients without Origin
// (scripts, curl) must send X-Requested-With: messanalyser instead. Origin is
// a standard header and survives HTTP/2 header compression; the custom header
// is not reliably visible on later HTTP/2 requests.
bool WebServer::same_origin(lws *wsi) {
    char origin[256] = "", host[256] = "";
    if (lws_hdr_copy(wsi, origin, sizeof origin, WSI_TOKEN_ORIGIN) > 0) {
        if (lws_hdr_copy(wsi, host, sizeof host, WSI_TOKEN_HTTP_COLON_AUTHORITY) <= 0)
            lws_hdr_copy(wsi, host, sizeof host, WSI_TOKEN_HOST);
        return host[0] && std::string(origin) == std::string("https://") + host;
    }
    char xr[32] = "";
    return lws_hdr_custom_copy(wsi, xr, sizeof xr, "x-requested-with:", 17) >= 0 && strcmp(xr, "messanalyser") == 0;
}

std::string WebServer::peer(lws *wsi) {
    char buf[64];
    const char *p = lws_get_peer_simple(wsi, buf, sizeof buf);
    return p ? p : "?";
}

const WebServer::Session *WebServer::session_for(lws *wsi) {
    char buf[96];
    size_t max = sizeof buf;
    if (lws_http_cookie_get(wsi, kCookie, buf, &max) != 0)
        return nullptr;
    auto it = sessions_.find(std::string(buf, max));
    if (it == sessions_.end() || it->second.expires_ms < wall_ms())
        return nullptr;
    return &it->second;
}

const WebCamera *WebServer::camera(const std::string &id) const {
    for (auto &c : cams_)
        if (c.cfg->id == id)
            return &c;
    return nullptr;
}

int WebServer::respond(lws *wsi, Conn &c, int status, const std::string &type, std::string body,
                       const std::string &extra_header) {
    unsigned char buf[LWS_PRE + 4096];
    unsigned char *start = buf + LWS_PRE, *p = start, *end = buf + sizeof buf - 1;
    if (lws_add_http_common_headers(wsi, unsigned(status), type.c_str(), body.size(), &p, end) ||
        !add_security_headers(wsi, &p, end) || !add_header(wsi, "cache-control:", "no-store", &p, end))
        return 1;
    if (!extra_header.empty()) {
        size_t colon = extra_header.find(':');
        if (!add_header(wsi, extra_header.substr(0, colon + 1).c_str(),
                        extra_header.substr(colon + 1), &p, end))
            return 1;
    }
    if (lws_finalize_write_http_header(wsi, start, &p, end))
        return 1;
    c.kind = Conn::Kind::Response;
    c.resp = std::move(body);
    c.resp_off = 0;
    lws_callback_on_writable(wsi);
    return 0;
}

int WebServer::serve_file(lws *wsi, const std::string &root, const std::string &rel, bool no_cache) {
    if (rel.find("..") != std::string::npos || root.empty())
        return -1;
    std::string path = root + "/" + rel;
    char rp[PATH_MAX];
    struct stat sb;
    // Containment: the resolved path must stay inside root (no symlink escapes).
    if (!realpath(path.c_str(), rp) || std::string(rp).rfind(root + "/", 0) != 0 ||
        stat(rp, &sb) != 0 || !S_ISREG(sb.st_mode))
        return -1;
    unsigned char hdr[1024];
    unsigned char *p = hdr, *end = hdr + sizeof hdr;
    if (!add_security_headers(wsi, &p, end) ||
        !add_header(wsi, "cache-control:", no_cache ? "no-cache" : "private, max-age=86400", &p, end))
        return 1;
    int n = lws_serve_http_file(wsi, rp, mime_for(rp).c_str(), reinterpret_cast<const char *>(hdr),
                                int(p - hdr));
    if (n < 0 || (n > 0 && lws_http_transaction_completed(wsi)))
        return 1;
    return 0;
}

// ---- HTTP ---------------------------------------------------------------------

int WebServer::on_http(lws *wsi, int reason, Conn *&c, void *in, size_t len) {
    switch (reason) {
    case LWS_CALLBACK_HTTP: {
        if (c)
            *c = Conn{};
        else
            c = new Conn;
        char *uri = nullptr;
        int ulen = 0;
        c->method = lws_http_get_uri_and_method(wsi, &uri, &ulen);
        c->uri = in ? std::string(static_cast<const char *>(in)) : std::string(uri ? uri : "", ulen > 0 ? size_t(ulen) : 0);
        if (c->method == LWSHUMETH_POST) {
            c->csrf_ok = same_origin(wsi);
            char tok[96];
            size_t max = sizeof tok;
            if (lws_http_cookie_get(wsi, kCookie, tok, &max) == 0)
                c->session_token.assign(tok, max);
            // Body follows (HTTP_BODY / HTTP_BODY_COMPLETION) unless there is none.
            if (lws_hdr_total_length(wsi, WSI_TOKEN_HTTP_CONTENT_LENGTH) <= 0) {
                c->post_handled = true;
                return handle_post(wsi, *c);
            }
            return 0;
        }
        if (c->method != LWSHUMETH_GET && c->method != LWSHUMETH_HEAD)
            return respond(wsi, *c, HTTP_STATUS_METHOD_NOT_ALLOWED, "text/plain", "method not allowed\n");
        return route(wsi, *c, "GET", c->uri);
    }
    case LWS_CALLBACK_HTTP_BODY:
        if (c) {
            if (c->body.size() + len > kMaxBody)
                c->body_too_big = true;
            else
                c->body.append(static_cast<const char *>(in), len);
        }
        return 0;
    case LWS_CALLBACK_HTTP_BODY_COMPLETION:
        if (!c)
            return -1;
        if (c->post_handled)
            return 0;  // already answered (no Content-Length)
        c->post_handled = true;
        return handle_post(wsi, *c);
    case LWS_CALLBACK_HTTP_WRITEABLE:
        if (!c)
            return 0;
        if (c->kind == Conn::Kind::Mjpeg)
            return write_mjpeg(wsi, *c);
        if (c->kind == Conn::Kind::Response) {
            unsigned char buf[LWS_PRE + 16384];
            size_t n = std::min(c->resp.size() - c->resp_off, sizeof buf - LWS_PRE);
            memcpy(buf + LWS_PRE, c->resp.data() + c->resp_off, n);
            c->resp_off += n;
            bool final = c->resp_off >= c->resp.size();
            if (lws_write(wsi, buf + LWS_PRE, n, final ? LWS_WRITE_HTTP_FINAL : LWS_WRITE_HTTP) < int(n))
                return -1;
            if (!final) {
                lws_callback_on_writable(wsi);
                return 0;
            }
            c->kind = Conn::Kind::Http;
            if (lws_http_transaction_completed(wsi))
                return -1;
        }
        return 0;
    case LWS_CALLBACK_HTTP_DROP_PROTOCOL:
    case LWS_CALLBACK_CLOSED_HTTP:
        if (c) {
            if (c->kind == Conn::Kind::Mjpeg && c->cam) {
                c->cam->mjpeg->remove_viewer();
                mjpeg_.erase(wsi);
            }
            delete c;
            c = nullptr;
        }
        return 0;
    default:
        return lws_callback_http_dummy(wsi, lws_callback_reasons(reason), &c, in, len);
    }
}

int WebServer::route(lws *wsi, Conn &c, const std::string &method, const std::string &uri) {
    if (uri.find("..") != std::string::npos)
        return respond(wsi, c, HTTP_STATUS_BAD_REQUEST, "text/plain", "bad path\n");

    // Public: the login page and what it needs.
    if (uri == "/login.html" || uri == "/css/app.css" || uri == "/js/login.js" ||
        uri == "/js/common.js" || uri == "/favicon.svg") {
        if (serve_file(wsi, www_real_, uri.substr(1), true) < 0)
            return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "text/plain", "not found\n");
        return 0;
    }

    const Session *s = session_for(wsi);
    if (!s) {
        if (uri.rfind("/api/", 0) == 0 || uri.rfind("/mjpeg/", 0) == 0)
            return respond(wsi, c, HTTP_STATUS_UNAUTHORIZED, "application/json",
                           R"({"error":"login required"})");
        return respond(wsi, c, HTTP_STATUS_FOUND, "text/plain", "", "location:/login.html");
    }

    if (uri == "/api/me") {
        JsonWriter j;
        j.begin_object().kv("user", s->user).kv("role", to_string(s->role)).end_object();
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", j.take());
    }
    if (uri == "/api/cameras")
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", api_cameras());
    if (uri == "/api/state")
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", api_state());
    if (uri == "/api/events")
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", api_events(wsi));
    if (uri == "/api/alerts")
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", api_alerts());
    if (uri == "/api/stats")
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", api_stats(wsi));
    if (uri.rfind("/api/heatmap/", 0) == 0)
        return api_heatmap(wsi, c, uri.substr(13));
    if (uri.rfind("/mjpeg/", 0) == 0)
        return start_mjpeg(wsi, c, uri.substr(7));
    if (uri.rfind("/snapshots/", 0) == 0) {
        if (serve_file(wsi, snap_real_, uri.substr(11), false) < 0)
            return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "text/plain", "not found\n");
        return 0;
    }
    if (uri.rfind("/api/", 0) == 0)
        return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "application/json", R"({"error":"no such endpoint"})");

    std::string rel = uri == "/" ? "index.html" : uri.substr(1);
    if (serve_file(wsi, www_real_, rel, true) < 0)
        return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "text/plain", "not found\n");
    (void)method;
    return 0;
}

int WebServer::handle_post(lws *wsi, Conn &c) {
    if (c.body_too_big)
        return respond(wsi, c, HTTP_STATUS_REQ_ENTITY_TOO_LARGE, "application/json", R"({"error":"too large"})");
    // CSRF: a custom header can't be sent cross-origin without a CORS preflight.
    if (!c.csrf_ok)
        return respond(wsi, c, HTTP_STATUS_FORBIDDEN, "application/json", R"({"error":"bad request origin"})");

    const int64_t now = wall_ms();
    if (c.uri == "/api/login") {
        const std::string ip = peer(wsi);
        Throttle &th = throttle_[ip];
        if (th.blocked_until_ms > now)
            return respond(wsi, c, 429 /* Too Many Requests */, "application/json",
                           R"({"ok":false,"error":"too many attempts, try again later"})");
        auto u = users_.verify(form_value(c.body, "user"), form_value(c.body, "pass"));
        if (!u) {
            if (now - th.first_ms > kThrottleWindowMs)
                th = Throttle{0, now, 0};
            if (++th.fails >= kThrottleFails) {
                th.blocked_until_ms = now + kThrottleBlockMs;
                LOGW("web: login from %s blocked after %d failures", ip.c_str(), th.fails);
            }
            LOGI("web: failed login for '%s' from %s", form_value(c.body, "user").c_str(), ip.c_str());
            return respond(wsi, c, HTTP_STATUS_UNAUTHORIZED, "application/json",
                           R"({"ok":false,"error":"wrong user name or password"})");
        }
        throttle_.erase(ip);
        std::string token = random_token();
        const int64_t ttl = int64_t(cfg_.web.session_hours * 3600 * 1000);
        sessions_[token] = {u->name, u->role, now + ttl};
        LOGI("web: %s (%s) logged in from %s", u->name.c_str(), to_string(u->role).c_str(), ip.c_str());
        JsonWriter j;
        j.begin_object().kv("ok", true).kv("user", u->name).kv("role", to_string(u->role)).end_object();
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", j.take(),
                       std::string("set-cookie:") + kCookie + "=" + token +
                           "; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age=" +
                           std::to_string(ttl / 1000));
    }

    // Session from the token captured with the request headers.
    const Session *s = nullptr;
    if (auto it = sessions_.find(c.session_token); !c.session_token.empty() && it != sessions_.end() &&
                                                   it->second.expires_ms >= now)
        s = &it->second;
    if (!s)
        return respond(wsi, c, HTTP_STATUS_UNAUTHORIZED, "application/json", R"({"error":"login required"})");

    if (c.uri == "/api/logout") {
        sessions_.erase(c.session_token);
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", R"({"ok":true})",
                       std::string("set-cookie:") + kCookie + "=; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age=0");
    }

    // /api/alerts/<id>/ack
    if (auto p = split(c.uri, '/'); p.size() == 4 && p[0] == "api" && p[1] == "alerts" && p[3] == "ack") {
        if (s->role != Role::Operator)
            return respond(wsi, c, HTTP_STATUS_FORBIDDEN, "application/json", R"({"error":"operator role required"})");
        if (!alerts_ || !alerts_->acknowledge(strtoull(p[2].c_str(), nullptr, 10), s->user + " (web)"))
            return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "application/json", R"({"error":"no such alert"})");
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", R"({"ok":true})");
    }

    // /api/tables/<camera>/<table>/reset
    auto parts = split(c.uri, '/');
    if (parts.size() == 5 && parts[0] == "api" && parts[1] == "tables" && parts[4] == "reset") {
        if (s->role != Role::Operator)
            return respond(wsi, c, HTTP_STATUS_FORBIDDEN, "application/json",
                           R"({"error":"operator role required"})");
        const WebCamera *cam = camera(url_decode(parts[2]));
        if (!cam)
            return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "application/json", R"({"error":"no such camera"})");
        std::string table = url_decode(parts[3]);
        cam->engine->reset_table(table);
        LOGI("web: %s reset table %s on camera %s", s->user.c_str(), table.c_str(), cam->cfg->id.c_str());
        return respond(wsi, c, HTTP_STATUS_OK, "application/json", R"({"ok":true})");
    }
    return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "application/json", R"({"error":"no such endpoint"})");
}

int WebServer::start_mjpeg(lws *wsi, Conn &c, const std::string &id) {
    const WebCamera *cam = camera(url_decode(id));
    if (!cam)
        return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "text/plain", "no such camera\n");
    unsigned char buf[LWS_PRE + 2048];
    unsigned char *start = buf + LWS_PRE, *p = start, *end = buf + sizeof buf - 1;
    if (lws_add_http_common_headers(wsi, HTTP_STATUS_OK, "multipart/x-mixed-replace; boundary=maframe",
                                    LWS_ILLEGAL_HTTP_CONTENT_LEN, &p, end) ||
        !add_security_headers(wsi, &p, end) || !add_header(wsi, "cache-control:", "no-store", &p, end) ||
        lws_finalize_write_http_header(wsi, start, &p, end))
        return 1;
    c.kind = Conn::Kind::Mjpeg;
    c.cam = cam;
    c.jpeg_seq = 0;
    cam->mjpeg->add_viewer();
    mjpeg_.insert(wsi);
    lws_set_timeout(wsi, NO_PENDING_TIMEOUT, 0);  // long-lived stream
    return 0;
}

int WebServer::write_mjpeg(lws *wsi, Conn &c) {
    // One bounded chunk per writable callback: large single writes stall
    // HTTP/2 flow control. A frame part is finished before the next starts.
    constexpr size_t kChunk = 16 * 1024;
    if (c.part_off >= c.part.size()) {
        auto jpg = c.cam->mjpeg->jpeg().take_if_newer(c.jpeg_seq);
        if (!jpg)
            return 0;  // the timer asks again when a new frame exists
        char head[128];
        int hn = snprintf(head, sizeof head,
                          "--maframe\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n\r\n", jpg->size());
        c.part.assign(head, head + hn);
        c.part.insert(c.part.end(), jpg->begin(), jpg->end());
        c.part.push_back('\r');
        c.part.push_back('\n');
        c.part_off = 0;
    }
    if (lws_send_pipe_choked(wsi)) {
        lws_callback_on_writable(wsi);
        return 0;
    }
    size_t n = std::min(kChunk, c.part.size() - c.part_off);
    unsigned char buf[LWS_PRE + kChunk];
    memcpy(buf + LWS_PRE, c.part.data() + c.part_off, n);
    if (lws_write(wsi, buf + LWS_PRE, n, LWS_WRITE_HTTP) < int(n))
        return -1;
    c.part_off += n;
    if (c.part_off < c.part.size())
        lws_callback_on_writable(wsi);
    return 0;
}

// ---- API bodies -----------------------------------------------------------------

std::string WebServer::api_cameras() {
    JsonWriter j;
    j.begin_array();
    for (auto &c : cams_) {
        StreamInfo si = c.src->stream_info();
        j.begin_object()
            .kv("id", c.cfg->id)
            .kv("name", c.cfg->name)
            .kv("live", c.src->connected())
            .kv("status", c.src->status())
            .kv("codec", si.codec)
            .kv("width", si.width)
            .kv("height", si.height)
            .kv("raw", c.fmp4->supported())
            .kv("codec_string", c.fmp4->codec_string())
            .end_object();
    }
    j.end_array();
    return j.take();
}

std::string WebServer::scene_json(const WebCamera &cam, const SceneState &st, bool tracks) {
    const double now = mono_now();
    auto poly = [](JsonWriter &j, const Polygon &p) {
        j.begin_array();
        for (auto &q : p)
            j.begin_array().value(double(q.x), 4).value(double(q.y), 4).end_array();
        j.end_array();
    };
    JsonWriter j;
    j.begin_object()
        .kv("type", "scene")
        .kv("camera", cam.cfg->id)
        .kv("name", cam.cfg->name)
        .kv("age", now - st.t, 3)
        .kv("detector", st.detector)
        .kv("tracker", st.tracker)
        .kv("fps", st.analysis_fps, 1)
        .kv("people", st.people)
        .kv("staff", st.staff)
        .kv("occupied", st.occupied);
    j.key("tables").begin_array();
    for (auto &t : st.tables) {
        j.begin_object()
            .kv("id", t.id)
            .kv("name", t.name)
            .kv("state", std::string(to_string(t.state)))
            .kv("count", t.count)
            .kv("raw", t.raw_count)
            .kv("seats", t.seats)
            .kv("over", t.over_seats)
            .kv("dropping", t.dropping)
            .kv("zoom", t.zoom)
            .kv("dwell", t.dwell, 1)
            .kv("alerts", int64_t(t.alerts))
            .kv("alerts_unacked", int64_t(t.alerts_unacked));
        j.key("since_staff");
        if (t.since_staff)
            j.value(*t.since_staff, 1);
        else
            j.null();
        j.key("poly");
        poly(j, t.poly);
        j.end_object();
    }
    j.end_array();
    if (tracks) {
        j.key("tracks").begin_array();
        for (auto &tk : st.tracks) {
            if (!tk.confirmed)
                continue;
            j.begin_array()
                .value(tk.id)
                .value(double(tk.box.x), 4)
                .value(double(tk.box.y), 4)
                .value(double(tk.box.w), 4)
                .value(double(tk.box.h), 4)
                .value(double(tk.vel.x), 4)
                .value(double(tk.vel.y), 4)
                .value(tk.staff)
                .end_array();
        }
        j.end_array();
        j.key("ignore").begin_array();
        for (auto &p : st.ignore)
            poly(j, p);
        j.end_array();
        j.key("staff_zones").begin_array();
        for (auto &p : st.staff_zones)
            poly(j, p);
        j.end_array();
    }
    j.end_object();
    return j.take();
}

std::string WebServer::api_state() {
    // Tables board: every camera's scene without tracks. scene_json() is the
    // single source of truth for the format, so concatenate its output.
    std::string body = "{\"cameras\":[";
    bool first = true;
    for (auto &c : cams_) {
        auto st = c.engine->scene().take();
        if (!st)
            continue;
        if (!first)
            body += ',';
        first = false;
        body += scene_json(c, *st, false);
    }
    body += "]}";
    return body;
}

std::string WebServer::api_events(lws *wsi) {
    EventQuery q;
    std::string v;
    if (!(v = urlarg(wsi, "from=")).empty())
        q.from_ms = strtoll(v.c_str(), nullptr, 10);
    if (!(v = urlarg(wsi, "to=")).empty())
        q.to_ms = strtoll(v.c_str(), nullptr, 10);
    q.camera = urlarg(wsi, "camera=");
    q.table = urlarg(wsi, "table=");
    q.type = urlarg(wsi, "type=");
    if (!(v = urlarg(wsi, "limit=")).empty())
        q.limit = std::clamp(atoi(v.c_str()), 1, 500);
    if (!(v = urlarg(wsi, "offset=")).empty())
        q.offset = std::max(0, atoi(v.c_str()));

    int64_t total = 0;
    auto rows = queries_.events(q, total);
    const std::string snap_prefix = "snapshot=" + cfg_.snapshots.dir + "/";
    JsonWriter j;
    j.begin_object().kv("total", total).key("rows").begin_array();
    for (auto &r : rows) {
        j.begin_object()
            .kv("id", r.id)
            .kv("ts", r.ts_ms)
            .kv("camera", r.camera)
            .kv("table", r.table)
            .kv("type", r.type)
            .kv("count", r.count)
            .kv("value", r.value, 1);
        // detail is "snapshot=<path>", or "<text>\nsnapshot=<path>" (alerts), or plain text.
        std::string text = r.detail;
        if (size_t at = r.detail.find(snap_prefix); at != std::string::npos) {
            j.kv("snapshot", "/snapshots/" + r.detail.substr(at + snap_prefix.size()));
            text = r.detail.substr(0, at);
            while (!text.empty() && (text.back() == '\n' || text.back() == ' '))
                text.pop_back();
        }
        j.kv("detail", text);
        j.end_object();
    }
    j.end_array().end_object();
    return j.take();
}

std::string WebServer::api_stats(lws *wsi) {
    std::string day = urlarg(wsi, "day=");
    int64_t start = local_midnight_ms(day);
    DayStats d = queries_.day(start);
    time_t secs = time_t(start / 1000);
    struct tm tm;
    char ds[16];
    strftime(ds, sizeof ds, "%Y-%m-%d", localtime_r(&secs, &tm));
    JsonWriter j;
    j.begin_object()
        .kv("day", ds)
        .kv("turns", d.turns)
        .kv("avg_dwell", d.avg_dwell_s, 1)
        .kv("avg_first_wait", d.avg_first_wait_s, 1);
    j.key("occupancy").begin_array();
    for (double o : d.occupancy) {
        if (o < 0)
            j.null();
        else
            j.value(o, 3);
    }
    j.end_array();
    j.key("tables").begin_array();
    for (auto &t : d.tables) {
        j.begin_object()
            .kv("camera", t.camera)
            .kv("table", t.table)
            .kv("turns", t.turns)
            .kv("avg_dwell", t.avg_dwell_s, 1)
            .kv("left", t.left)
            .kv("max_party", t.max_party)
            .kv("avg_first_wait", t.avg_first_wait_s, 1)
            .kv("waits", t.waits)
            .end_object();
    }
    j.end_array().end_object();
    return j.take();
}

// ---- WebSocket ------------------------------------------------------------------

int WebServer::on_ws(lws *wsi, int reason, Conn *&c, void *in, size_t len, bool fmp4) {
    switch (reason) {
    case LWS_CALLBACK_FILTER_PROTOCOL_CONNECTION:
        return session_for(wsi) ? 0 : 1;  // reject unauthenticated upgrades
    case LWS_CALLBACK_ESTABLISHED: {
        const Session *s = session_for(wsi);
        if (!s)
            return -1;
        c = new Conn;
        c->kind = fmp4 ? Conn::Kind::Fmp4 : Conn::Kind::Meta;
        c->user = s->user;
        c->role = s->role;
        (fmp4 ? fmp4_ : meta_).insert(wsi);
        return 0;
    }
    case LWS_CALLBACK_RECEIVE: {
        if (!c || len > 1024)
            return -1;
        std::string msg(static_cast<const char *>(in), len);
        if (!fmp4) {
            c->cams.clear();
            c->scene_seq.clear();
            std::string cams = form_value(msg, "cams");
            for (auto &id : split(cams, ','))
                if (auto *cam = camera(id))
                    c->cams.push_back(cam);
            if (cams == "*")
                for (auto &cam : cams_)
                    c->cams.push_back(&cam);
            c->tracks = form_value(msg, "tracks") != "0";
            lws_callback_on_writable(wsi);
            return 0;
        }
        // fMP4: one camera per connection.
        if (c->attached)
            return 0;
        const WebCamera *cam = camera(form_value(msg, "cam"));
        if (!cam) {
            c->out.push_back({text_msg(R"({"type":"error","error":"no such camera"})"), false});
        } else if (!cam->fmp4->supported()) {
            JsonWriter j;
            j.begin_object().kv("type", "unsupported").kv("codec", cam->fmp4->codec_string()).end_object();
            c->out.push_back({text_msg(j.take()), false});
        } else {
            c->cam = cam;
            c->attached = true;
            c->gen = 0;
            c->frag_seq = 0;
            cam->fmp4->add_viewer();
        }
        lws_callback_on_writable(wsi);
        return 0;
    }
    case LWS_CALLBACK_SERVER_WRITEABLE:
        return c ? write_ws(wsi, *c) : 0;
    case LWS_CALLBACK_CLOSED:
        if (c) {
            if (c->attached && c->cam)
                c->cam->fmp4->remove_viewer();
            delete c;
            c = nullptr;
        }
        meta_.erase(wsi);
        fmp4_.erase(wsi);
        return 0;
    default:
        return 0;
    }
}

int WebServer::write_ws(lws *wsi, Conn &c) {
    if (c.out.empty()) {
        if (c.kind == Conn::Kind::Meta) {
            for (auto *cam : c.cams) {
                uint64_t &seen = c.scene_seq[cam->cfg->id];
                if (auto st = cam->engine->scene().take_if_newer(seen))
                    c.out.push_back({text_msg(scene_json(*cam, *st, c.tracks)), false});
            }
        } else if (c.attached) {
            Fmp4Muxer &m = *c.cam->fmp4;
            if (m.generation() != c.gen) {
                auto init = m.init_segment();
                if (init) {
                    c.gen = m.generation();
                    c.frag_seq = 0;
                    JsonWriter j;
                    j.begin_object()
                        .kv("type", "init")
                        .kv("codec", m.codec_string())
                        .kv("camera", c.cam->cfg->id)
                        .end_object();
                    c.out.push_back({text_msg(j.take()), false});
                    c.out.push_back({init, true});
                }
            }
            if (c.gen == m.generation() && c.gen != 0) {
                uint64_t last = 0;
                for (auto &f : m.fragments_after(c.frag_seq, last)) {
                    // Share the fragment bytes; no copy per viewer until the write.
                    c.out.push_back({std::shared_ptr<const std::vector<uint8_t>>(f, &f->data), true});
                }
                c.frag_seq = last;
            }
        }
    }
    if (c.out.empty())
        return 0;
    if (c.kind == Conn::Kind::Fmp4 && c.out.size() > kMaxWsQueue) {
        // Slow client: drop the backlog and restart from the next GOP start.
        c.out.clear();
        c.frag_seq = 0;
        return 0;
    }
    if (lws_send_pipe_choked(wsi)) {
        lws_callback_on_writable(wsi);
        return 0;
    }
    WsMsg m = std::move(c.out.front());
    c.out.pop_front();
    std::vector<unsigned char> buf(LWS_PRE + m.data->size());
    memcpy(buf.data() + LWS_PRE, m.data->data(), m.data->size());
    if (lws_write(wsi, buf.data() + LWS_PRE, m.data->size(),
                  m.binary ? LWS_WRITE_BINARY : LWS_WRITE_TEXT) < int(m.data->size()))
        return -1;
    if (!c.out.empty())
        lws_callback_on_writable(wsi);
    return 0;
}

} // namespace ma

namespace ma {

std::string WebServer::api_alerts() {
    JsonWriter j;
    j.begin_array();
    if (alerts_) {
        auto list = alerts_->active();
        std::sort(list.begin(), list.end(), [](const Alert &a, const Alert &b) { return a.raised_ms > b.raised_ms; });
        for (auto &a : list) {
            std::string cam_name = a.camera;
            if (auto *c = camera(a.camera))
                cam_name = c->cfg->name;
            j.begin_object()
                .kv("id", int64_t(a.id))
                .kv("type", to_string(a.type))
                .kv("camera", a.camera)
                .kv("camera_name", cam_name)
                .kv("table", a.table)
                .kv("message", a.message)
                .kv("raised", a.raised_ms)
                .kv("acked", a.acked)
                .kv("acked_by", a.acked_by)
                .end_object();
        }
    }
    j.end_array();
    return j.take();
}

} // namespace ma

extern "C" {
#include <libswscale/swscale.h>
}
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace ma {

// GET /api/heatmap/<camera>?group=guests|staff|all&window=hour|today[&day=YYYY-MM-DD][&background=1]
//   PNG (transparent overlay) by default; JPEG over the current camera frame with background=1.
int WebServer::api_heatmap(lws *wsi, Conn &c, const std::string &id) {
    const WebCamera *cam = camera(url_decode(id));
    if (!cam)
        return respond(wsi, c, HTTP_STATUS_NOT_FOUND, "application/json", R"({"error":"no such camera"})");
    HeatGroup g;
    HeatWindow w;
    if (!parse_heat(urlarg(wsi, "group="), urlarg(wsi, "window="), g, w))
        return respond(wsi, c, HTTP_STATUS_BAD_REQUEST, "application/json", R"({"error":"bad group/window"})");
    const std::string day = urlarg(wsi, "day=");
    cv::Mat grid = day.empty() || w == HeatWindow::Hour ? cam->engine->heatmap().grid(g, w)
                                                        : cam->engine->heatmap().day_grid(day, g);
    if (grid.empty())
        grid = cv::Mat::zeros(Heatmap::kH, Heatmap::kW, CV_32F);  // no data for that day

    // Camera aspect ratio, so the overlay lines up with the letterboxed video.
    const StreamInfo si = cam->src->stream_info();
    const int W = 640, H = si.width > 0 ? std::max(2, int(std::lround(640.0 * si.height / si.width))) : 360;
    cv::Mat rgba = Heatmap::render(grid, W, H), bgra;
    cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
    std::vector<uint8_t> out;
    if (urlarg(wsi, "background=") == "1") {
        cv::Mat bg(H, W, CV_8UC3, cv::Scalar(40, 40, 40));
        if (auto f = cam->src->frames().take()) {
            const AVFrame *av = f->av;
            SwsContext *sws = sws_getContext(av->width, av->height, AVPixelFormat(av->format), W, H,
                                             AV_PIX_FMT_BGR24, SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (sws) {
                uint8_t *dst[1] = {bg.data};
                int stride[1] = {int(bg.step)};
                sws_scale(sws, av->data, av->linesize, 0, av->height, dst, stride);
                sws_freeContext(sws);
            }
        }
        // Dim the photo a little so the heat reads, then alpha-blend.
        bg.convertTo(bg, -1, 0.75);
        for (int y = 0; y < H; ++y) {
            uint8_t *d = bg.ptr<uint8_t>(y);
            const uint8_t *s = bgra.ptr<uint8_t>(y);
            for (int x = 0; x < W; ++x, d += 3, s += 4) {
                const float a = s[3] / 255.f;
                for (int k = 0; k < 3; ++k)
                    d[k] = uint8_t(d[k] * (1 - a) + s[k] * a);
            }
        }
        cv::imencode(".jpg", bg, out, {cv::IMWRITE_JPEG_QUALITY, 85});
        return respond(wsi, c, HTTP_STATUS_OK, "image/jpeg", std::string(out.begin(), out.end()));
    }
    cv::imencode(".png", bgra, out);
    return respond(wsi, c, HTTP_STATUS_OK, "image/png", std::string(out.begin(), out.end()));
}

} // namespace ma
