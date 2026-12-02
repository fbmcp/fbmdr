// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// HTTP client built on libcurl's multi interface: many requests in flight on
// reused (keep-alive, HTTP/2 multiplexed) connections, retries with
// exponential backoff and Retry-After, and a token bucket rate limit.
#pragma once

#include "core/common.h"
#include "core/memory.h"

#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fbmdr {

struct HttpRequest {
    std::string              method = "POST";
    std::string              url;
    std::vector<std::string> headers; // "Name: value"
    Buf                      body;
    uint32_t                 timeout_ms = 30000;
    uint64_t                 rows       = 0; // rows carried (for stats)
    int                      attempt    = 0;
};

struct HttpResult {
    long        status = 0;      // 0 = transport failure
    std::string error;           // transport error text
    std::string body;            // response body (truncated to 64 KiB)
    double      retry_after = -1; // seconds from Retry-After, -1 if none
};

struct HttpPolicy {
    int               concurrency    = 4;
    int               max_retries    = 3;
    uint32_t          backoff_ms     = 200;
    uint32_t          max_backoff_ms = 30000;
    std::vector<long> retry_status   = {408, 429, 500, 502, 503, 504};
    std::vector<long> success_status;      // empty = any 2xx
    bool              retry_transport = true;
    double            requests_per_sec = 0; // 0 = unlimited
    bool              http2            = true;
    bool              verify_tls       = true;
    std::string       ca_file;
    std::string       proxy;
};

// Called once per request with its final outcome (after retries).
typedef std::function<void(const HttpRequest &, const HttpResult &, bool ok)> HttpDone;

class HttpEngine {
public:
    HttpEngine(const HttpPolicy &policy, HttpDone done);
    ~HttpEngine();
    HttpEngine(const HttpEngine &)            = delete;
    HttpEngine &operator=(const HttpEngine &) = delete;

    // Queue a request for the dedicated I/O thread; blocks while the bounded
    // submission queue is full.
    void add(std::unique_ptr<HttpRequest> req);
    // Wait for every request (including retries) to finish.
    void drain();

    bool is_success(long status) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace fbmdr
