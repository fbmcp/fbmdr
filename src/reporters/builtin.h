// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Shared helpers for built-in reporters.
//
// A built-in reporter is a normal fbmdr.hpp reporter compiled into the core.
// To add one: create src/reporters/<name>/ with a CMakeLists.txt that calls
// fbmdr_add_reporter(NAME <name> SOURCES ...), and in the source write
//
//   FBMDR_BUILTIN_REPORTER(<name>, MyReporterClass, caps)
//
// No other file needs to change; CMake generates the registration list.
#pragma once

#include "fbmdr.hpp"

#include "core/memory.h"
#include "core/threads.h"
#include "encode/encode.h"
#include "encode/file_writer.h"

#include <memory>
#include <string>
#include <vector>

#define FBMDR_BUILTIN_REPORTER(name, Class, caps)                                    \
    extern "C" const fbmdr_reporter_vtable *fbmdr_builtin_reporter_##name(void) {    \
        return fbmdr::vtable_for<Class>(#name, caps);                                  \
    }

namespace fbmdr {

// Encode a batch in parallel slices on the core thread pool, then hand the
// slices (in order) to the caller. Each slice buffer is reused across calls.
class ParallelEncoder {
public:
    // encode(begin, end, out) must append rows [begin, end) to out.
    template <typename F> std::vector<Buf *> &run(const fbmdr_host_api *host, uint64_t rows, F &&encode) {
        const uint64_t min_rows = 2048;
        size_t         parts    = 1;
        if (rows >= 2 * min_rows) parts = (size_t)std::min<uint64_t>(rows / min_rows, 64);
        while (bufs_.size() < parts) bufs_.push_back(std::make_unique<Buf>());
        out_.clear();
        for (size_t i = 0; i < parts; ++i) {
            bufs_[i]->clear();
            out_.push_back(bufs_[i].get());
        }
        if (parts == 1) {
            encode(0, rows, *bufs_[0]);
            return out_;
        }
        struct Ctx {
            F                 *fn;
            uint64_t           rows;
            size_t             parts;
            std::vector<Buf *> *out;
        } ctx{&encode, rows, parts, &out_};
        host->parallel_for(
            parts,
            [](void *p, uint64_t b, uint64_t e, uint32_t) {
                Ctx *c = (Ctx *)p;
                for (uint64_t i = b; i < e; ++i) {
                    uint64_t rb = c->rows * i / c->parts, re = c->rows * (i + 1) / c->parts;
                    (*c->fn)(rb, re, *(*c->out)[i]);
                }
            },
            &ctx);
        return out_;
    }

private:
    std::vector<std::unique_ptr<Buf>> bufs_;
    std::vector<Buf *>                out_;
};

inline char single_char_option(const Options &o, const char *key, char def) {
    std::string s = o.string(key, std::string(1, def));
    if (s == "\\t" || s == "tab") return '\t';
    if (s.size() != 1) throw ReporterError(std::string("option '") + key + "' must be a single character", FBMDR_ERR_CONFIG);
    return s[0];
}

} // namespace fbmdr
