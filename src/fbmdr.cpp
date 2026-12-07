// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// C API: every exported function catches all exceptions and returns a status.
#include "fbmdr.h"

#include "config.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/mmap.h"
#include "core/simd.h"
#include "host_api.h"
#include "license/license.h"
#include "pipeline.h"
#include "registry.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <new>
#include <sstream>
#include <string>

using namespace fbmdr;

struct fbmdr_ctx {
    Config                    cfg;
    std::unique_ptr<Registry> reg;
    std::string               base_dir; // directory of the config file
    license::VerifiedLicense  license;  // checked before every report
    mutable std::mutex        err_mu;
    std::string               last_error;
    std::atomic<bool>         cancel{false};
    std::mutex                run_mu;
    bool                      running = false;
};

struct fbmdr_stream {
    fbmdr_ctx                *ctx = nullptr;
    std::unique_ptr<Pipeline> pipeline;
    uint64_t                  t0 = 0;
};

namespace {

thread_local std::string tl_error;

uint64_t now_ns() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void set_err(const fbmdr_ctx *ctx, const std::string &msg) {
    if (ctx) {
        std::lock_guard<std::mutex> lock(ctx->err_mu);
        const_cast<fbmdr_ctx *>(ctx)->last_error = msg;
    } else {
        tl_error = msg;
    }
}

template <typename F> fbmdr_status guarded(const fbmdr_ctx *ctx, F &&f) {
    try {
        return f();
    } catch (const Error &e) {
        set_err(ctx, e.what());
        return e.status();
    } catch (const std::bad_alloc &) {
        set_err(ctx, "out of memory");
        return FBMDR_ERR_NO_MEMORY;
    } catch (const std::exception &e) {
        set_err(ctx, e.what());
        return FBMDR_ERR_INTERNAL;
    } catch (...) {
        set_err(ctx, "unknown error");
        return FBMDR_ERR_INTERNAL;
    }
}

void copy_cstr(char *dst, size_t cap, const std::string &src) {
    size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

fbmdr_status write_license_info(const license::LicenseInfo &info, fbmdr_license_info *out) {
    if (!out || out->size < sizeof(fbmdr_license_info)) return FBMDR_ERR_INVALID_ARG;
    out->state         = (int32_t)info.state;
    out->usable        = info.usable ? 1 : 0;
    out->in_grace      = info.in_grace ? 1 : 0;
    out->expiring_soon = info.expiring_soon ? 1 : 0;
    out->status        = (int32_t)info.status;
    out->max_major     = info.max_major;
    out->expires_at    = info.expires_at;
    out->grace_ends_at = info.grace_ends_at;
    copy_cstr(out->customer, sizeof(out->customer), info.customer);
    copy_cstr(out->license_id, sizeof(out->license_id), info.license_id);
    return FBMDR_OK;
}

// FBMDR_OK when ctx's license is usable now; otherwise sets the error and
// returns FBMDR_ERR_LICENSE_*.
fbmdr_status check_license(const fbmdr_ctx *ctx) {
    fbmdr_status st = license::CheckCachedLicense(ctx->license);
    if (st != FBMDR_OK) {
        license::LicenseState state = st == FBMDR_ERR_LICENSE_EXPIRED && ctx->license.initially_usable
                                          ? license::LicenseState::kExpired
                                          : ctx->license.info.state;
        set_err(ctx, license::StateMessage(state));
    }
    return st;
}

std::string read_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) fail(FBMDR_ERR_NOT_FOUND, "cannot open config file: " + path);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string dir_of(const std::string &path) {
    size_t s = path.find_last_of("/\\");
    return s == std::string::npos ? std::string() : path.substr(0, s);
}

fbmdr_status create_ctx(const char *json, size_t len, const std::string &base_dir, fbmdr_ctx **out) {
    if (!out) return FBMDR_ERR_INVALID_ARG;
    *out = nullptr;
    return guarded(nullptr, [&] {
        if (!json) fail(FBMDR_ERR_INVALID_ARG, "config is NULL");
        auto ctx      = std::make_unique<fbmdr_ctx>();
        ctx->cfg      = parse_config(json, len);
        ctx->reg      = std::make_unique<Registry>();
        ctx->base_dir = base_dir;
        ctx->license  = license::ResolveAndVerify({}, {});
        if (const char *env = std::getenv("FBMDR_PLUGIN_PATH")) {
            std::string list = env;
            size_t      i    = 0;
            while (i <= list.size()) {
#if defined(_WIN32)
                size_t sep = list.find(';', i);
#else
                size_t sep = list.find(':', i);
#endif
                std::string dir = list.substr(i, sep == std::string::npos ? std::string::npos : sep - i);
                if (!dir.empty()) ctx->reg->load_dir(dir);
                if (sep == std::string::npos) break;
                i = sep + 1;
            }
        }
        *out = ctx.release();
        return FBMDR_OK;
    });
}

// Runs one report on ctx. body(pipeline) feeds the input.
template <typename Body> fbmdr_status run_report(fbmdr_ctx *ctx, fbmdr_stats *stats, Body &&body) {
    if (!ctx) return FBMDR_ERR_INVALID_ARG;
    std::unique_lock<std::mutex> lock(ctx->run_mu, std::try_to_lock);
    if (!lock.owns_lock() || ctx->running) {
        set_err(ctx, "a report is already running on this context");
        return FBMDR_ERR_INVALID_ARG;
    }
    if (stats) std::memset(stats, 0, sizeof(*stats));
    if (fbmdr_status lst = check_license(ctx); lst != FBMDR_OK) return lst;
    ctx->cancel = false;
    MemTracker::reset_peak();
    uint64_t t0 = now_ns();
    return guarded(ctx, [&] {
        Pipeline p(ctx->cfg, *ctx->reg, &ctx->cancel, ctx->base_dir);
        p.start();
        try {
            body(p);
        } catch (const Error &e) {
            p.set_error(e.status(), e.what());
        }
        std::string  err;
        fbmdr_status st = p.finish(stats, &err);
        if (stats) {
            stats->elapsed_ns  = now_ns() - t0;
            stats->peak_memory = MemTracker::peak();
        }
        if (st != FBMDR_OK) set_err(ctx, err);
        return st;
    });
}

} // namespace

extern "C" {

const char *fbmdr_version(void) {
#define FBMDR_STR2(x) #x
#define FBMDR_STR(x)  FBMDR_STR2(x)
    return FBMDR_STR(FBMDR_VERSION_MAJOR) "." FBMDR_STR(FBMDR_VERSION_MINOR) "." FBMDR_STR(FBMDR_VERSION_PATCH);
}

int fbmdr_attest(const uint8_t nonce[32], uint8_t out_mac[64]) {
    return license::Attest(fbmdr_version(), nonce, out_mac) ? FBMDR_OK : FBMDR_ERR_INVALID_ARG;
}

const char *fbmdr_status_str(fbmdr_status st) {
    switch (st) {
    case FBMDR_OK: return "ok";
    case FBMDR_ERR_INVALID_ARG: return "invalid argument";
    case FBMDR_ERR_CONFIG: return "invalid configuration";
    case FBMDR_ERR_IO: return "I/O error";
    case FBMDR_ERR_PARSE: return "malformed input";
    case FBMDR_ERR_TYPE: return "type error";
    case FBMDR_ERR_NO_MEMORY: return "out of memory";
    case FBMDR_ERR_NOT_FOUND: return "not found";
    case FBMDR_ERR_ABI: return "incompatible reporter ABI";
    case FBMDR_ERR_REPORTER: return "reporter error";
    case FBMDR_ERR_HTTP: return "HTTP error";
    case FBMDR_ERR_CANCELLED: return "cancelled";
    case FBMDR_ERR_UNSUPPORTED: return "not supported in this build";
    case FBMDR_ERR_INTERNAL: return "internal error";
    case FBMDR_ERR_LICENSE_MISSING: return "no fbmdr license";
    case FBMDR_ERR_LICENSE_INVALID: return "invalid fbmdr license";
    case FBMDR_ERR_LICENSE_EXPIRED: return "fbmdr license expired";
    }
    return "unknown status";
}

const char *fbmdr_features(void) {
    static const std::string f = [] {
        std::string s = simd::simd_name();
#if defined(FBMDR_HAS_CURL)
        s += ",curl";
#endif
#if defined(FBMDR_HAS_REPORTER_SQLITE)
        s += ",sqlite";
#endif
#if defined(FBMDR_HAS_REPORTER_XLSX)
        s += ",xlsx";
#endif
#if defined(FBMDR_HAS_REPORTER_DUCKDB)
        s += ",duckdb";
#endif
        return s;
    }();
    return f.c_str();
}

void fbmdr_set_log_callback(fbmdr_log_fn fn, void *user) { log_set_callback(fn, user); }
void fbmdr_set_log_level(fbmdr_log_level level) { log_set_level(level); }

fbmdr_status fbmdr_ctx_create_from_config(const char *json, size_t len, fbmdr_ctx **out) {
    return create_ctx(json, len, std::string(), out);
}

fbmdr_status fbmdr_ctx_create_from_config_file(const char *path, fbmdr_ctx **out) {
    if (!out) return FBMDR_ERR_INVALID_ARG;
    *out = nullptr;
    if (!path) {
        set_err(nullptr, "config path is NULL");
        return FBMDR_ERR_INVALID_ARG;
    }
    std::string  text;
    fbmdr_status st = guarded(nullptr, [&] {
        text = read_file(path);
        return FBMDR_OK;
    });
    if (st != FBMDR_OK) return st;
    return create_ctx(text.data(), text.size(), dir_of(path), out);
}

void fbmdr_ctx_free(fbmdr_ctx *ctx) {
    try {
        delete ctx;
    } catch (...) {
    }
}

fbmdr_status fbmdr_ctx_set_license(fbmdr_ctx *ctx, const char *path, const char *text) {
    if (!ctx) return FBMDR_ERR_INVALID_ARG;
    return guarded(ctx, [&] {
        std::lock_guard<std::mutex> lock(ctx->run_mu);
        if (ctx->running) fail(FBMDR_ERR_INVALID_ARG, "a report is running on this context");
        ctx->license = license::ResolveAndVerify(text ? std::string_view(text) : std::string_view(),
                                                 path ? std::string_view(path) : std::string_view());
        if (ctx->license.info.status != FBMDR_OK) set_err(ctx, license::StateMessage(ctx->license.info.state));
        return ctx->license.info.status;
    });
}

fbmdr_status fbmdr_ctx_license_info(const fbmdr_ctx *ctx, fbmdr_license_info *out) {
    if (!ctx) return FBMDR_ERR_INVALID_ARG;
    license::LicenseInfo info = ctx->license.info;
    fbmdr_status         now  = license::CheckCachedLicense(ctx->license);
    if (now == FBMDR_ERR_LICENSE_EXPIRED && info.usable) {
        info.state         = license::LicenseState::kExpired;
        info.usable        = false;
        info.in_grace      = false;
        info.expiring_soon = false;
        info.status        = now;
    }
    return write_license_info(info, out);
}

fbmdr_status fbmdr_verify_license(const char *token, fbmdr_license_info *out) {
    return guarded(nullptr, [&] {
        return write_license_info(license::VerifyWithDefaults(token ? std::string_view(token) : std::string_view()).info, out);
    });
}

const char *fbmdr_last_error(const fbmdr_ctx *ctx) {
    if (!ctx) return tl_error.c_str();
    std::lock_guard<std::mutex> lock(ctx->err_mu);
    return ctx->last_error.c_str();
}

void fbmdr_cancel(fbmdr_ctx *ctx) {
    if (ctx) ctx->cancel.store(true);
}

fbmdr_status fbmdr_register_reporter(fbmdr_ctx *ctx, const fbmdr_reporter_vtable *vt) {
    if (!ctx) return FBMDR_ERR_INVALID_ARG;
    return guarded(ctx, [&] {
        ctx->reg->add(vt, "host application");
        return FBMDR_OK;
    });
}

fbmdr_status fbmdr_load_plugin(fbmdr_ctx *ctx, const char *path) {
    if (!ctx || !path) return FBMDR_ERR_INVALID_ARG;
    return guarded(ctx, [&] {
        ctx->reg->load_plugin(path);
        return FBMDR_OK;
    });
}

size_t fbmdr_reporter_count(const fbmdr_ctx *ctx) { return ctx ? ctx->reg->size() : 0; }

const char *fbmdr_reporter_name(const fbmdr_ctx *ctx, size_t i) {
    if (!ctx || i >= ctx->reg->size()) return nullptr;
    return ctx->reg->name(i).c_str();
}

fbmdr_status fbmdr_report_file(fbmdr_ctx *ctx, const char *path, fbmdr_stats *stats) {
    if (!ctx || !path) return FBMDR_ERR_INVALID_ARG;
    auto map = std::make_shared<MappedFile>();
    fbmdr_status st = guarded(ctx, [&] {
        map->open(path);
        return FBMDR_OK;
    });
    if (st != FBMDR_OK) return st;
    return run_report(ctx, stats, [&](Pipeline &p) { p.process_buffer(map->data(), map->size(), map, map.get()); });
}

fbmdr_status fbmdr_report_buffer(fbmdr_ctx *ctx, const void *data, size_t len, fbmdr_stats *stats) {
    if (!ctx || (!data && len)) return FBMDR_ERR_INVALID_ARG;
    return run_report(ctx, stats, [&](Pipeline &p) { p.process_buffer((const char *)data, len, nullptr, nullptr); });
}

fbmdr_status fbmdr_stream_open(fbmdr_ctx *ctx, fbmdr_stream **out) {
    if (!ctx || !out) return FBMDR_ERR_INVALID_ARG;
    *out = nullptr;
    {
        std::unique_lock<std::mutex> lock(ctx->run_mu, std::try_to_lock);
        if (!lock.owns_lock() || ctx->running) {
            set_err(ctx, "a report is already running on this context");
            return FBMDR_ERR_INVALID_ARG;
        }
        if (fbmdr_status lst = check_license(ctx); lst != FBMDR_OK) return lst;
        ctx->running = true;
    }
    ctx->cancel = false;
    MemTracker::reset_peak();
    auto         s  = std::make_unique<fbmdr_stream>();
    s->ctx          = ctx;
    s->t0           = now_ns();
    fbmdr_status st = guarded(ctx, [&] {
        s->pipeline = std::make_unique<Pipeline>(ctx->cfg, *ctx->reg, &ctx->cancel, ctx->base_dir);
        s->pipeline->start();
        return FBMDR_OK;
    });
    if (st != FBMDR_OK) {
        std::lock_guard<std::mutex> lock(ctx->run_mu);
        ctx->running = false;
        return st;
    }
    *out = s.release();
    return FBMDR_OK;
}

fbmdr_status fbmdr_stream_feed(fbmdr_stream *s, const void *data, size_t len) {
    if (!s || (!data && len)) return FBMDR_ERR_INVALID_ARG;
    return guarded(s->ctx, [&] {
        s->pipeline->stream_feed((const char *)data, len);
        return s->pipeline->stopped() ? FBMDR_ERR_CANCELLED : FBMDR_OK;
    });
}

fbmdr_status fbmdr_stream_close(fbmdr_stream *s, fbmdr_stats *stats) {
    if (!s) return FBMDR_ERR_INVALID_ARG;
    std::unique_ptr<fbmdr_stream> owner(s);
    fbmdr_ctx                    *ctx = s->ctx;
    if (stats) std::memset(stats, 0, sizeof(*stats));
    fbmdr_status st = guarded(ctx, [&] {
        try {
            s->pipeline->stream_end();
        } catch (const Error &e) {
            s->pipeline->set_error(e.status(), e.what());
        }
        std::string  err;
        fbmdr_status r = s->pipeline->finish(stats, &err);
        if (stats) {
            stats->elapsed_ns  = now_ns() - s->t0;
            stats->peak_memory = MemTracker::peak();
        }
        if (r != FBMDR_OK) set_err(ctx, err);
        return r;
    });
    guarded(ctx, [&] {
        s->pipeline.reset();
        return FBMDR_OK;
    });
    std::lock_guard<std::mutex> lock(ctx->run_mu);
    ctx->running = false;
    return st;
}

const fbmdr_host_api *fbmdr_host(void) { return host_api(); }

} // extern "C"
