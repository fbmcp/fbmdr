// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Memory accounting, growable byte buffers and bump arenas.
//
// Like a ggml context, an Arena hands out memory from large blocks with a
// pointer bump and is reset (not freed) between batches, so the hot path does
// no per-row malloc. After a reset, multiple blocks are merged into one block
// of the combined size, so steady state is a single allocation per batch.
#pragma once

#include "core/common.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace fbmdr {

// Process wide counter of bytes held by arenas and buffers. Used for stats
// (peak memory) only, never for control flow.
struct MemTracker {
    static void     add(size_t n);
    static void     sub(size_t n);
    static uint64_t current();
    static uint64_t peak();
    static void     reset_peak();
};

// Growable byte buffer. Layout compatible with fbmdr_buffer.
class Buf {
public:
    Buf() = default;
    explicit Buf(size_t cap) { reserve(cap); }
    ~Buf() { release(); }
    Buf(const Buf &)            = delete;
    Buf &operator=(const Buf &) = delete;
    Buf(Buf &&o) noexcept : data_(o.data_), len_(o.len_), cap_(o.cap_) { o.data_ = nullptr, o.len_ = o.cap_ = 0; }
    Buf &operator=(Buf &&o) noexcept {
        if (this != &o) {
            release();
            data_ = o.data_, len_ = o.len_, cap_ = o.cap_;
            o.data_ = nullptr, o.len_ = o.cap_ = 0;
        }
        return *this;
    }

    char       *data() { return data_; }
    const char *data() const { return data_; }
    size_t      size() const { return len_; }
    size_t      capacity() const { return cap_; }
    bool        empty() const { return len_ == 0; }
    void        clear() { len_ = 0; }
    void        resize(size_t n) { reserve(n), len_ = n; }

    void reserve(size_t n) {
        if (n > cap_) grow(n);
    }
    // Make room for n more bytes and return a pointer to them (commit with
    // advance()).
    FBMDR_INLINE char *ensure(size_t n) {
        if (FBMDR_UNLIKELY(len_ + n > cap_)) grow(len_ + n);
        return data_ + len_;
    }
    FBMDR_INLINE void advance(size_t n) { len_ += n; }

    FBMDR_INLINE void append(const void *p, size_t n) {
        char *d = ensure(n);
        std::memcpy(d, p, n);
        len_ += n;
    }
    FBMDR_INLINE void append(const char *s) { append(s, std::strlen(s)); }
    FBMDR_INLINE void append(const std::string &s) { append(s.data(), s.size()); }
    FBMDR_INLINE void push(char c) {
        if (FBMDR_UNLIKELY(len_ + 1 > cap_)) grow(len_ + 1);
        data_[len_++] = c;
    }

    // Hand the memory to a C fbmdr_buffer (ownership moves).
    void move_to(fbmdr_buffer *out) {
        out->data = data_, out->len = len_, out->cap = cap_;
        data_ = nullptr, len_ = cap_ = 0;
    }
    // Take ownership of an fbmdr_buffer.
    void adopt(fbmdr_buffer *in) {
        release();
        data_ = in->data, len_ = (size_t)in->len, cap_ = (size_t)in->cap;
        in->data = nullptr, in->len = in->cap = 0;
    }

    void release() {
        if (data_) {
            std::free(data_);
            MemTracker::sub(cap_);
        }
        data_ = nullptr, len_ = cap_ = 0;
    }

private:
    void grow(size_t need);

    char  *data_ = nullptr;
    size_t len_  = 0;
    size_t cap_  = 0;
};

class Arena {
public:
    explicit Arena(size_t block_size = 1u << 20) : block_size_(block_size) {}
    ~Arena();
    Arena(const Arena &)            = delete;
    Arena &operator=(const Arena &) = delete;

    FBMDR_INLINE void *alloc(size_t n, size_t align = 16) {
        if (FBMDR_LIKELY(cur_ < blocks_.size())) {
            Block &b   = blocks_[cur_];
            size_t off = align_up(b.used, align);
            if (FBMDR_LIKELY(off + n <= b.size)) {
                b.used = off + n;
                return b.data + off;
            }
        }
        return alloc_slow(n, align);
    }
    template <typename T> T *alloc_array(size_t n) { return (T *)alloc(n * sizeof(T), alignof(T) < 16 ? 16 : alignof(T)); }

    char *dup(const char *p, size_t n) {
        char *d = (char *)alloc(n, 1);
        std::memcpy(d, p, n);
        return d;
    }

    // Forget all allocations, keep the memory. Merges blocks into one.
    void reset();
    // Bytes reserved from the system.
    size_t capacity() const { return capacity_; }

private:
    struct Block {
        char  *data;
        size_t size;
        size_t used;
    };
    void *alloc_slow(size_t n, size_t align);
    void  free_all();

    std::vector<Block> blocks_;
    size_t             cur_      = 0;
    size_t             capacity_ = 0;
    size_t             block_size_;
};

} // namespace fbmdr
