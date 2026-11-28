// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "http_client.h"

#include "core/log.h"
#include "core/memory.h"
#include "host_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

#if defined(FBMDR_HAS_CURL)
#  include <curl/curl.h>
#endif

namespace fbmdr {

#if defined(FBMDR_HAS_CURL)

namespace {

void global_init() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

size_t write_cb(char *p, size_t sz, size_t n, void *ud) {
    auto  *s     = (std::string *)ud;
    size_t bytes = sz * n;
    if (s->size() < (64u << 10)) s->append(p, std::min(bytes, (size_t)(64u << 10) - s->size()));
    return bytes;
}

struct HeaderCapture {
    double retry_after = -1;
};

size_t header_cb(char *p, size_t sz, size_t n, void *ud) {
    size_t bytes = sz * n;
    auto  *hc    = (HeaderCapture *)ud;
    const char name[] = "retry-after:";
    if (bytes > sizeof(name) - 1) {
        bool match = true;
        for (size_t i = 0; i < sizeof(name) - 1; ++i)
            if ((char)std::tolower((unsigned char)p[i]) != name[i]) {
                match = false;
                break;
            }
        if (match) {
            std::string v(p + sizeof(name) - 1, bytes - (sizeof(name) - 1));
            char       *end = nullptr;
            double      d   = std::strtod(v.c_str(), &end);
            if (end != v.c_str()) hc->retry_after = d;
        }
    }
    return bytes;
}

CURL *make_easy(const HttpRequest &r, const HttpPolicy &pol, curl_slist **hdrs, std::string *resp, HeaderCapture *hc,
                char *errbuf) {
    CURL *e = curl_easy_init();
    if (!e) return nullptr;
    curl_easy_setopt(e, CURLOPT_URL, r.url.c_str());
    curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, r.method.c_str());
    if (r.method == "GET" || r.method == "HEAD") {
        if (r.method == "HEAD") curl_easy_setopt(e, CURLOPT_NOBODY, 1L);
    } else {
        curl_easy_setopt(e, CURLOPT_POSTFIELDS, r.body.data());
        curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)r.body.size());
    }
    *hdrs = nullptr;
    for (const auto &h : r.headers) *hdrs = curl_slist_append(*hdrs, h.c_str());
    // Avoid "Expect: 100-continue" round trips on large bodies.
    *hdrs = curl_slist_append(*hdrs, "Expect:");
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, *hdrs);
    curl_easy_setopt(e, CURLOPT_TIMEOUT_MS, (long)(r.timeout_ms ? r.timeout_ms : 30000));
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, &write_cb);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, resp);
    curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, &header_cb);
    curl_easy_setopt(e, CURLOPT_HEADERDATA, hc);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(e, CURLOPT_USERAGENT, "fbmdr/0.1");
    if (pol.http2) curl_easy_setopt(e, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_2TLS);
    if (!pol.verify_tls) {
        curl_easy_setopt(e, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(e, CURLOPT_SSL_VERIFYHOST, 0L);
    }
    if (!pol.ca_file.empty()) curl_easy_setopt(e, CURLOPT_CAINFO, pol.ca_file.c_str());
    if (!pol.proxy.empty()) curl_easy_setopt(e, CURLOPT_PROXY, pol.proxy.c_str());
    return e;
}

using Clock = std::chrono::steady_clock;

} // namespace

struct HttpEngine::Impl {
    struct Transfer {
        std::unique_ptr<HttpRequest> req;
        CURL                        *easy = nullptr;
        curl_slist                  *hdrs = nullptr;
        std::string                  resp;
        HeaderCapture                hc;
        char                         errbuf[CURL_ERROR_SIZE] = {0};
    };
    struct Delayed {
        Clock::time_point            at;
        std::unique_ptr<HttpRequest> req;
    };

    HttpPolicy                              pol;
    HttpDone                                done;
    CURLM                                  *multi = nullptr;
    std::vector<std::unique_ptr<Transfer>>  active;
    std::deque<Delayed>                     delayed; // sorted by time
    std::mt19937                            rng{12345};
    // Token bucket.
    double            tokens = 0;
    Clock::time_point last_refill = Clock::now();

    void wait_for_token() {
        if (pol.requests_per_sec <= 0) return;
        for (;;) {
            auto   now = Clock::now();
            double dt  = std::chrono::duration<double>(now - last_refill).count();
            last_refill = now;
            tokens      = std::min(tokens + dt * pol.requests_per_sec, std::max(1.0, pol.requests_per_sec));
            if (tokens >= 1) {
                tokens -= 1;
                return;
            }
            double wait_s = (1 - tokens) / pol.requests_per_sec;
            // Keep transfers moving while we wait.
            int numfds = 0;
            curl_multi_poll(multi, nullptr, 0, (int)std::max(1.0, wait_s * 1000), &numfds);
            perform();
        }
    }

    void start(std::unique_ptr<HttpRequest> req) {
        wait_for_token();
        auto t = std::make_unique<Transfer>();
        t->req = std::move(req);
        t->req->attempt++;
        t->easy = make_easy(*t->req, pol, &t->hdrs, &t->resp, &t->hc, t->errbuf);
        if (!t->easy) {
            HttpResult r;
            r.error = "curl_easy_init failed";
            done(*t->req, r, false);
            return;
        }
        curl_easy_setopt(t->easy, CURLOPT_PRIVATE, t.get());
        curl_multi_add_handle(multi, t->easy);
        active.push_back(std::move(t));
    }

    void schedule_retry(std::unique_ptr<HttpRequest> req, double retry_after) {
        double base = (double)pol.backoff_ms * std::pow(2.0, (double)(req->attempt - 1));
        base        = std::min(base, (double)pol.max_backoff_ms);
        std::uniform_real_distribution<double> jitter(0.5, 1.0);
        double ms = base * jitter(rng);
        if (retry_after >= 0) ms = std::max(ms, retry_after * 1000);
        Delayed d{Clock::now() + std::chrono::milliseconds((int64_t)ms), std::move(req)};
        auto    it = std::upper_bound(delayed.begin(), delayed.end(), d.at, [](Clock::time_point a, const Delayed &x) { return a < x.at; });
        delayed.insert(it, std::move(d));
    }

    bool retryable(const HttpResult &r) const {
        if (r.status == 0) return pol.retry_transport;
        return std::find(pol.retry_status.begin(), pol.retry_status.end(), r.status) != pol.retry_status.end();
    }

    void finish_transfer(Transfer *t, CURLcode code) {
        HttpResult r;
        if (code == CURLE_OK) {
            curl_easy_getinfo(t->easy, CURLINFO_RESPONSE_CODE, &r.status);
        } else {
            r.status = 0;
            r.error  = t->errbuf[0] ? t->errbuf : curl_easy_strerror(code);
        }
        r.body        = std::move(t->resp);
        r.retry_after = t->hc.retry_after;
        curl_multi_remove_handle(multi, t->easy);
        curl_easy_cleanup(t->easy);
        curl_slist_free_all(t->hdrs);
        t->easy = nullptr;
        t->hdrs = nullptr;

        std::unique_ptr<HttpRequest> req = std::move(t->req);
        auto it = std::find_if(active.begin(), active.end(), [&](const std::unique_ptr<Transfer> &x) { return x.get() == t; });
        if (it != active.end()) active.erase(it);

        bool ok = r.status != 0 && is_success(r.status);
        if (!ok && retryable(r) && req->attempt <= pol.max_retries) {
            FBMDR_LOG_DEBUG("http: retrying %s (attempt %d, status %ld %s)", req->url.c_str(), req->attempt, r.status, r.error.c_str());
            schedule_retry(std::move(req), r.retry_after);
            return;
        }
        done(*req, r, ok);
    }

    bool is_success(long st) const {
        if (pol.success_status.empty()) return st >= 200 && st < 300;
        return std::find(pol.success_status.begin(), pol.success_status.end(), st) != pol.success_status.end();
    }

    void perform() {
        int running = 0;
        curl_multi_perform(multi, &running);
        int      left = 0;
        CURLMsg *m;
        while ((m = curl_multi_info_read(multi, &left))) {
            if (m->msg != CURLMSG_DONE) continue;
            Transfer *t = nullptr;
            curl_easy_getinfo(m->easy_handle, CURLINFO_PRIVATE, (char **)&t);
            finish_transfer(t, m->data.result);
        }
    }

    // Start due retries while there is capacity.
    void start_due() {
        auto now = Clock::now();
        while (!delayed.empty() && delayed.front().at <= now && (int)active.size() < pol.concurrency) {
            auto req = std::move(delayed.front().req);
            delayed.pop_front();
            start(std::move(req));
        }
    }

    // One round of waiting + progress.
    void step() {
        start_due();
        int timeout = 100;
        if (!delayed.empty()) {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(delayed.front().at - Clock::now()).count();
            timeout = (int)std::max<int64_t>(0, std::min<int64_t>(ms, 100));
        }
        if (!active.empty()) {
            int numfds = 0;
            curl_multi_poll(multi, nullptr, 0, timeout, &numfds);
            perform();
        } else if (!delayed.empty() && timeout > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(timeout));
        }
    }
};

HttpEngine::HttpEngine(const HttpPolicy &policy, HttpDone done) : impl_(new Impl()) {
    global_init();
    impl_->pol  = policy;
    impl_->done = std::move(done);
    if (impl_->pol.concurrency < 1) impl_->pol.concurrency = 1;
    impl_->multi = curl_multi_init();
    curl_multi_setopt(impl_->multi, CURLMOPT_PIPELINING, CURLPIPE_MULTIPLEX);
    curl_multi_setopt(impl_->multi, CURLMOPT_MAX_HOST_CONNECTIONS, (long)impl_->pol.concurrency);
    impl_->tokens = 1;
}

HttpEngine::~HttpEngine() {
    for (auto &t : impl_->active) {
        curl_multi_remove_handle(impl_->multi, t->easy);
        curl_easy_cleanup(t->easy);
        curl_slist_free_all(t->hdrs);
    }
    impl_->active.clear();
    curl_multi_cleanup(impl_->multi);
}

bool HttpEngine::is_success(long status) const { return impl_->is_success(status); }

void HttpEngine::add(std::unique_ptr<HttpRequest> req) {
    while ((int)(impl_->active.size() + impl_->delayed.size()) >= impl_->pol.concurrency) impl_->step();
    impl_->start(std::move(req));
    impl_->perform();
}

void HttpEngine::drain() {
    while (!impl_->active.empty() || !impl_->delayed.empty()) impl_->step();
}

fbmdr_status http_request_blocking(const fbmdr_http_request *req, fbmdr_http_response *resp) {
    if (!req || !resp || !req->url) return FBMDR_ERR_INVALID_ARG;
    global_init();
    HttpRequest r;
    r.method     = req->method ? req->method : "POST";
    r.url        = req->url;
    r.timeout_ms = req->timeout_ms;
    if (req->body) r.body.assign(req->body, (size_t)req->body_len);
    for (size_t i = 0; i < req->num_headers; ++i)
        r.headers.push_back(std::string(req->headers[i].name) + ": " + req->headers[i].value);
    HttpPolicy    pol;
    curl_slist   *hdrs = nullptr;
    std::string   body;
    HeaderCapture hc;
    char          errbuf[CURL_ERROR_SIZE] = {0};
    CURL         *e = make_easy(r, pol, &hdrs, &body, &hc, errbuf);
    if (!e) return FBMDR_ERR_HTTP;
    CURLcode code = curl_easy_perform(e);
    long     st   = 0;
    if (code == CURLE_OK) curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &st);
    curl_easy_cleanup(e);
    curl_slist_free_all(hdrs);
    resp->status = st;
    Buf b;
    b.append(body.data(), body.size());
    b.move_to(&resp->body);
    if (code != CURLE_OK) log_msg(FBMDR_LOG_WARN, errbuf[0] ? errbuf : curl_easy_strerror(code));
    return code == CURLE_OK ? FBMDR_OK : FBMDR_ERR_HTTP;
}

#else // !FBMDR_HAS_CURL

struct HttpEngine::Impl {};
HttpEngine::HttpEngine(const HttpPolicy &, HttpDone) { fail(FBMDR_ERR_UNSUPPORTED, "fbmdr was built without libcurl (FBMDR_CURL=OFF)"); }
HttpEngine::~HttpEngine() = default;
bool HttpEngine::is_success(long) const { return false; }
void HttpEngine::add(std::unique_ptr<HttpRequest>) {}
void HttpEngine::drain() {}

fbmdr_status http_request_blocking(const fbmdr_http_request *, fbmdr_http_response *) { return FBMDR_ERR_UNSUPPORTED; }

#endif

} // namespace fbmdr
