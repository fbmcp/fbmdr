// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Common helpers shared by every part of the core.
#pragma once

#include "fbmdr_reporter.h"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

#if defined(__GNUC__) || defined(__clang__)
#  define FBMDR_LIKELY(x)   __builtin_expect(!!(x), 1)
#  define FBMDR_UNLIKELY(x) __builtin_expect(!!(x), 0)
#  define FBMDR_INLINE      inline __attribute__((always_inline))
#  define FBMDR_NOINLINE    __attribute__((noinline))
#else
#  define FBMDR_LIKELY(x)   (x)
#  define FBMDR_UNLIKELY(x) (x)
#  define FBMDR_INLINE      inline
#  define FBMDR_NOINLINE
#endif

namespace fbmdr {

// Internal error type. Thrown only on setup / slow paths (config, file open,
// reporter creation) and always caught at the C API boundary.
class Error : public std::runtime_error {
public:
    Error(fbmdr_status st, const std::string &msg) : std::runtime_error(msg), status_(st) {}
    fbmdr_status status() const { return status_; }

private:
    fbmdr_status status_;
};

[[noreturn]] inline void fail(fbmdr_status st, const std::string &msg) { throw Error(st, msg); }

// Byte view into input memory (zero copy).
struct Span {
    const char *ptr = nullptr;
    size_t      len = 0;
};

inline size_t align_up(size_t n, size_t a) { return (n + a - 1) & ~(a - 1); }

} // namespace fbmdr
