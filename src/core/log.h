// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Process wide logging used by the core and exposed to reporters.
#pragma once

#include "fbmdr_reporter.h"

#include <string>

namespace fbmdr {

typedef void (*LogFn)(fbmdr_log_level level, const char *msg, void *user);

void log_set_callback(LogFn fn, void *user);
void log_set_level(fbmdr_log_level level);
bool log_enabled(fbmdr_log_level level);
void log_msg(fbmdr_log_level level, const char *msg);

void logf(fbmdr_log_level level, const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

} // namespace fbmdr

#define FBMDR_LOG_DEBUG(...) ::fbmdr::logf(FBMDR_LOG_DEBUG, __VA_ARGS__)
#define FBMDR_LOG_INFO(...)  ::fbmdr::logf(FBMDR_LOG_INFO, __VA_ARGS__)
#define FBMDR_LOG_WARN(...)  ::fbmdr::logf(FBMDR_LOG_WARN, __VA_ARGS__)
#define FBMDR_LOG_ERROR(...) ::fbmdr::logf(FBMDR_LOG_ERROR, __VA_ARGS__)
