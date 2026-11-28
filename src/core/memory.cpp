// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "core/memory.h"

namespace fbmdr {

namespace {
std::atomic<uint64_t> g_cur{0};
std::atomic<uint64_t> g_peak{0};
} // namespace

void MemTracker::add(size_t n) {
    uint64_t now  = g_cur.fetch_add(n, std::memory_order_relaxed) + n;
    uint64_t peak = g_peak.load(std::memory_order_relaxed);
    while (now > peak && !g_peak.compare_exchange_weak(peak, now, std::memory_order_relaxed)) {
    }
}
void     MemTracker::sub(size_t n) { g_cur.fetch_sub(n, std::memory_order_relaxed); }
uint64_t MemTracker::current() { return g_cur.load(std::memory_order_relaxed); }
uint64_t MemTracker::peak() { return g_peak.load(std::memory_order_relaxed); }
void     MemTracker::reset_peak() { g_peak.store(g_cur.load(std::memory_order_relaxed), std::memory_order_relaxed); }

void Buf::grow(size_t need) {
    size_t cap = cap_ ? cap_ : 256;
    while (cap < need) cap += cap / 2 + 64;
    char *d = (char *)std::realloc(data_, cap);
    if (!d) throw Error(FBMDR_ERR_NO_MEMORY, "out of memory growing buffer");
    MemTracker::add(cap - cap_);
    data_ = d;
    cap_  = cap;
}

Arena::~Arena() { free_all(); }

void Arena::free_all() {
    for (Block &b : blocks_) std::free(b.data);
    MemTracker::sub(capacity_);
    blocks_.clear();
    capacity_ = 0;
    cur_      = 0;
}

void *Arena::alloc_slow(size_t n, size_t align) {
    // Try the following (already allocated) blocks first.
    while (cur_ + 1 < blocks_.size()) {
        ++cur_;
        Block &b   = blocks_[cur_];
        size_t off = align_up(b.used, align);
        if (off + n <= b.size) {
            b.used = off + n;
            return b.data + off;
        }
    }
    size_t size = block_size_;
    if (!blocks_.empty()) size = blocks_.back().size * 2; // geometric growth
    if (size < n + align) size = n + align;
    char *d = (char *)std::malloc(size);
    if (!d) throw Error(FBMDR_ERR_NO_MEMORY, "out of memory in arena");
    MemTracker::add(size);
    capacity_ += size;
    blocks_.push_back({d, size, 0});
    cur_       = blocks_.size() - 1;
    Block &b   = blocks_[cur_];
    size_t off = align_up((size_t)(uintptr_t)0, align); // block start is malloc aligned (16)
    b.used     = off + n;
    return b.data + off;
}

void Arena::reset() {
    if (blocks_.size() > 1) {
        // Merge into one block so the next batch needs a single allocation.
        size_t total = capacity_;
        free_all();
        char *d = (char *)std::malloc(total);
        if (!d) throw Error(FBMDR_ERR_NO_MEMORY, "out of memory in arena");
        MemTracker::add(total);
        capacity_ = total;
        blocks_.push_back({d, total, 0});
    } else if (!blocks_.empty()) {
        blocks_[0].used = 0;
    }
    cur_ = 0;
}

} // namespace fbmdr
