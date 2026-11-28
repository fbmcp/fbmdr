// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "batch.h"

#include <cstring>

namespace fbmdr {

void Batch::init(const Schema &s, uint64_t cap) {
    arena.reset();
    size_t n = s.fields.size();
    cols.resize(n);
    validity.resize(n);
    values.resize(n);
    has_null.assign(n, 0);
    capacity = cap;
    rows     = 0;
    size_t vbytes = (size_t)((cap + 7) / 8);
    for (size_t i = 0; i < n; ++i) {
        const FieldSpec &f = s.fields[i];
        values[i]          = (char *)arena.alloc(type_size(f.type) * (size_t)cap, 64);
        validity[i]        = (uint8_t *)arena.alloc(vbytes, 64);
        std::memset(validity[i], 0, vbytes);
        cols[i].name     = f.name.c_str();
        cols[i].type     = f.type;
        cols[i].values   = values[i];
        cols[i].validity = validity[i];
    }
    pub             = fbmdr_batch{};
    pub.struct_size = sizeof(fbmdr_batch);
    pub.num_columns = (uint32_t)n;
    pub.columns     = cols.data();
    pub.internal    = this;
}

void Batch::finish() {
    for (size_t i = 0; i < cols.size(); ++i) cols[i].validity = has_null[i] ? validity[i] : nullptr;
    pub.num_rows = rows;
}

BatchPool::~BatchPool() {
    for (Batch *b : free_) delete b;
}

Batch *BatchPool::acquire(const Schema &s, uint64_t capacity) {
    Batch *b = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!free_.empty()) {
            b = free_.back();
            free_.pop_back();
        }
    }
    if (!b) b = new Batch();
    b->init(s, capacity);
    b->refs.store(0, std::memory_order_relaxed);
    b->on_release = nullptr;
    b->owner = b->chunk = nullptr;
    return b;
}

void BatchPool::recycle(Batch *b) {
    std::lock_guard<std::mutex> lock(mu_);
    free_.push_back(b);
}

} // namespace fbmdr
