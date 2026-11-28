// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "encode/zip_writer.h"

#include <miniz.h>

#include <cstring>

#if defined(__ARM_FEATURE_CRC32)
#  include <arm_acle.h>
#endif

namespace fbmdr {

// ------------------------------------------------------------------ CRC-32

uint32_t crc32_update(uint32_t crc, const void *data, size_t n) {
#if defined(__ARM_FEATURE_CRC32)
    // ARMv8 CRC32 instructions use the same polynomial as ZIP (0x04C11DB7).
    const uint8_t *p = (const uint8_t *)data;
    uint32_t       c = ~crc;
    while (n >= 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        c = __crc32d(c, v);
        p += 8, n -= 8;
    }
    while (n--) c = __crc32b(c, *p++);
    return ~c;
#else
    return (uint32_t)mz_crc32(crc, (const unsigned char *)data, n);
#endif
}

namespace {
uint32_t gf2_times(const uint32_t *mat, uint32_t vec) {
    uint32_t sum = 0;
    while (vec) {
        if (vec & 1) sum ^= *mat;
        vec >>= 1;
        ++mat;
    }
    return sum;
}
void gf2_square(uint32_t *sq, const uint32_t *mat) {
    for (int n = 0; n < 32; ++n) sq[n] = gf2_times(mat, mat[n]);
}
} // namespace

// From zlib's crc32_combine (Mark Adler): CRC of A||B from CRC(A), CRC(B), len(B).
uint32_t crc32_combine(uint32_t crc1, uint32_t crc2, uint64_t len2) {
    if (len2 == 0) return crc1;
    uint32_t even[32], odd[32];
    odd[0]       = 0xedb88320u;
    uint32_t row = 1;
    for (int n = 1; n < 32; ++n) odd[n] = row, row <<= 1;
    gf2_square(even, odd);
    gf2_square(odd, even);
    do {
        gf2_square(even, odd);
        if (len2 & 1) crc1 = gf2_times(even, crc1);
        len2 >>= 1;
        if (!len2) break;
        gf2_square(odd, even);
        if (len2 & 1) crc1 = gf2_times(odd, crc1);
        len2 >>= 1;
    } while (len2);
    return crc1 ^ crc2;
}

// ------------------------------------------------------------------ deflate

namespace {
mz_bool put_cb(const void *p, int len, void *user) {
    ((Buf *)user)->append(p, (size_t)len);
    return MZ_TRUE;
}
} // namespace

Deflater::Deflater(int level) : comp_(std::malloc(sizeof(tdefl_compressor))), level_(level) {
    if (!comp_) throw Error(FBMDR_ERR_NO_MEMORY, "out of memory (deflate)");
}
Deflater::~Deflater() { std::free(comp_); }

void Deflater::compress(const char *data, size_t n, bool finish, Buf &out) {
    auto    *d     = (tdefl_compressor *)comp_;
    mz_uint  flags = tdefl_create_comp_flags_from_zip_params(level_, -15, MZ_DEFAULT_STRATEGY);
    tdefl_init(d, &put_cb, &out, (int)flags);
    // Feed in pieces (miniz takes size_t, but keep calls moderate).
    const size_t piece = 1u << 20;
    size_t       off   = 0;
    while (n - off > piece) {
        tdefl_compress_buffer(d, data + off, piece, TDEFL_NO_FLUSH);
        off += piece;
    }
    tdefl_compress_buffer(d, data + off, n - off, finish ? TDEFL_FINISH : TDEFL_SYNC_FLUSH);
}

// ------------------------------------------------------------------ zip

namespace {
void le16(Buf &b, uint16_t v) {
    char c[2] = {(char)(v & 0xff), (char)(v >> 8)};
    b.append(c, 2);
}
void le32(Buf &b, uint32_t v) {
    char c[4] = {(char)(v & 0xff), (char)((v >> 8) & 0xff), (char)((v >> 16) & 0xff), (char)(v >> 24)};
    b.append(c, 4);
}
void le64(Buf &b, uint64_t v) {
    le32(b, (uint32_t)v);
    le32(b, (uint32_t)(v >> 32));
}
const uint16_t kDosTime = 0;      // 00:00:00
const uint16_t kDosDate = (46 << 9) | (1 << 5) | 1; // 2026-01-01
} // namespace

void ZipWriter::open(const std::string &path) {
    out_.open(path);
    buf_.reserve(1u << 20);
}

void ZipWriter::put(const void *p, size_t n) {
    buf_.append(p, n);
    pos_ += n;
    if (buf_.size() >= (1u << 20)) flush_buf();
}

void ZipWriter::flush_buf() {
    if (buf_.size()) out_.write(buf_.data(), buf_.size());
    buf_.clear();
}

void ZipWriter::begin_entry(const std::string &name) {
    if (in_entry_) end_entry();
    in_entry_ = true;
    cur_      = Entry{name, pos_, 0, 0, 0};
    pending_.clear();
    Buf h;
    le32(h, 0x04034b50);
    le16(h, 20);          // version needed
    le16(h, 1u << 3);     // flags: sizes in data descriptor
    le16(h, 8);           // deflate
    le16(h, kDosTime);
    le16(h, kDosDate);
    le32(h, 0);           // crc (descriptor)
    le32(h, 0);           // csize
    le32(h, 0);           // usize
    le16(h, (uint16_t)name.size());
    le16(h, 0);           // extra
    h.append(name);
    put(h.data(), h.size());
}

void ZipWriter::write_compressed(const Buf &compressed, uint32_t crc, uint64_t raw_len) {
    if (!pending_.empty()) {
        // Flush small pending data first as its own (sync-flushed) slice.
        Deflater d(level_);
        Buf      c;
        d.compress(pending_.data(), pending_.size(), false, c);
        uint32_t pc = crc32_update(0, pending_.data(), pending_.size());
        cur_.crc    = cur_.usize ? crc32_combine(cur_.crc, pc, pending_.size()) : pc;
        cur_.usize += pending_.size();
        cur_.csize += c.size();
        put(c.data(), c.size());
        pending_.clear();
    }
    flush_buf();
    out_.write(compressed.data(), compressed.size()); // large: bypass buffer
    pos_ += compressed.size();
    cur_.crc = cur_.usize ? crc32_combine(cur_.crc, crc, raw_len) : crc;
    cur_.usize += raw_len;
    cur_.csize += compressed.size();
}

void ZipWriter::write_small(const char *data, size_t n) { pending_.append(data, n); }

void ZipWriter::end_entry() {
    if (!in_entry_) return;
    // Final slice (may be empty) terminates the deflate stream.
    Deflater d(level_);
    Buf      c;
    d.compress(pending_.data(), pending_.size(), true, c);
    if (pending_.size()) {
        uint32_t pc = crc32_update(0, pending_.data(), pending_.size());
        cur_.crc    = cur_.usize ? crc32_combine(cur_.crc, pc, pending_.size()) : pc;
        cur_.usize += pending_.size();
    }
    cur_.csize += c.size();
    put(c.data(), c.size());
    pending_.clear();
    if (cur_.csize > 0xFFFFFFFFull || cur_.usize > 0xFFFFFFFFull)
        throw Error(FBMDR_ERR_IO, "zip entry '" + cur_.name + "' exceeds 4 GiB");
    Buf dd;
    le32(dd, 0x08074b50);
    le32(dd, cur_.crc);
    le32(dd, (uint32_t)cur_.csize);
    le32(dd, (uint32_t)cur_.usize);
    put(dd.data(), dd.size());
    entries_.push_back(cur_);
    in_entry_ = false;
}

void ZipWriter::close() {
    if (in_entry_) end_entry();
    uint64_t cd_start = pos_;
    for (const Entry &e : entries_) {
        bool z64 = e.offset > 0xFFFFFFFFull;
        Buf  h;
        le32(h, 0x02014b50);
        le16(h, z64 ? 45 : 20); // made by
        le16(h, z64 ? 45 : 20); // needed
        le16(h, 1u << 3);
        le16(h, 8);
        le16(h, kDosTime);
        le16(h, kDosDate);
        le32(h, e.crc);
        le32(h, (uint32_t)e.csize);
        le32(h, (uint32_t)e.usize);
        le16(h, (uint16_t)e.name.size());
        le16(h, z64 ? 12 : 0); // extra
        le16(h, 0);            // comment
        le16(h, 0);            // disk
        le16(h, 0);            // internal attrs
        le32(h, 0);            // external attrs
        le32(h, z64 ? 0xFFFFFFFFu : (uint32_t)e.offset);
        h.append(e.name);
        if (z64) {
            le16(h, 0x0001);
            le16(h, 8);
            le64(h, e.offset);
        }
        put(h.data(), h.size());
    }
    uint64_t cd_size = pos_ - cd_start;
    bool     z64     = cd_start > 0xFFFFFFFFull || entries_.size() > 0xFFFF;
    if (z64) {
        uint64_t z64_eocd = pos_;
        Buf      h;
        le32(h, 0x06064b50);
        le64(h, 44);
        le16(h, 45);
        le16(h, 45);
        le32(h, 0);
        le32(h, 0);
        le64(h, entries_.size());
        le64(h, entries_.size());
        le64(h, cd_size);
        le64(h, cd_start);
        le32(h, 0x07064b50); // locator
        le32(h, 0);
        le64(h, z64_eocd);
        le32(h, 1);
        put(h.data(), h.size());
    }
    Buf h;
    le32(h, 0x06054b50);
    le16(h, 0);
    le16(h, 0);
    le16(h, z64 ? 0xFFFF : (uint16_t)entries_.size());
    le16(h, z64 ? 0xFFFF : (uint16_t)entries_.size());
    le32(h, z64 ? 0xFFFFFFFFu : (uint32_t)cd_size);
    le32(h, z64 ? 0xFFFFFFFFu : (uint32_t)cd_start);
    le16(h, 0);
    put(h.data(), h.size());
    flush_buf();
    out_.close();
}

} // namespace fbmdr
