// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Columnar batches (the "tensors" of fbmdr) and their pool.
//
// A batch owns one arena. Column arrays and unescaped strings come from it.
// Batches are reference counted: every reporter holds one reference while it
// writes the batch; when the last reference goes, the batch returns to the
// pool (its arena is reset, not freed) and its owner is notified.
#pragma once

#include "core/memory.h"
#include "schema.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace fbmdr {

struct Batch;
typedef void (*BatchReleaseFn)(Batch *b, void *owner);

struct Batch {
    fbmdr_batch               pub{};
    std::vector<fbmdr_column> cols;
    std::vector<uint8_t *>    validity;
    std::vector<char *>       values;
    std::vector<uint8_t>      has_null;
    Arena                     arena{1u << 20};
    uint64_t                  capacity = 0;
    uint64_t                  rows     = 0;
    std::atomic<int>          refs{0};

    // Set by the pipeline.
    BatchReleaseFn on_release = nullptr;
    void          *owner      = nullptr;
    void          *chunk      = nullptr;

    void init(const Schema &s, uint64_t capacity);
    // Publish rows/columns into pub (sets validity to NULL for columns
    // without nulls).
    void finish();

    template <typename T> T *col(size_t i) { return (T *)values[i]; }

    FBMDR_INLINE void set_valid(size_t col, uint64_t row, bool valid) {
        uint8_t &byte = validity[col][row >> 3];
        uint8_t  bit  = (uint8_t)(1u << (row & 7));
        if (valid) byte |= bit;
        else byte &= (uint8_t)~bit, has_null[col] = 1;
    }

    void retain() { refs.fetch_add(1, std::memory_order_relaxed); }
    void release() {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1 && on_release) on_release(this, owner);
    }

    static Batch *from_pub(const fbmdr_batch *b) { return (Batch *)b->internal; }
};

class BatchPool {
public:
    ~BatchPool();
    Batch *acquire(const Schema &s, uint64_t capacity);
    void   recycle(Batch *b);

private:
    std::mutex           mu_;
    std::vector<Batch *> free_;
};

} // namespace fbmdr
