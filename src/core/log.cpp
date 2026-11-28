// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "core/log.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace fbmdr {

namespace {
std::mutex                    g_mutex;
LogFn                         g_fn   = nullptr;
void                         *g_user = nullptr;
std::atomic<int>              g_level{FBMDR_LOG_WARN};

const char *level_name(fbmdr_log_level l) {
    switch (l) {
    case FBMDR_LOG_DEBUG: return "debug";
    case FBMDR_LOG_INFO: return "info";
    case FBMDR_LOG_WARN: return "warn";
    default: return "error";
    }
}
} // namespace

void log_set_callback(LogFn fn, void *user) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_fn   = fn;
    g_user = user;
}

void log_set_level(fbmdr_log_level level) { g_level.store(level, std::memory_order_relaxed); }

bool log_enabled(fbmdr_log_level level) { return (int)level >= g_level.load(std::memory_order_relaxed); }

void log_msg(fbmdr_log_level level, const char *msg) {
    if (!log_enabled(level)) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_fn) {
        g_fn(level, msg, g_user);
    } else {
        std::fprintf(stderr, "fbmdr[%s]: %s\n", level_name(level), msg);
    }
}

void logf(fbmdr_log_level level, const char *fmt, ...) {
    if (!log_enabled(level)) return;
    char    buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log_msg(level, buf);
}

} // namespace fbmdr
