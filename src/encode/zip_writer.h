// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Streaming ZIP writer with parallel deflate (pigz style).
//
// Entry data is compressed in independent slices on the thread pool. Every
// slice except the last ends with a deflate sync flush, so concatenating the
// slices gives one valid deflate stream. CRC-32 is computed per slice and
// combined. Sizes go in a data descriptor after the data, so nothing is
// buffered. ZIP64 records are added only when the archive grows past 4 GiB.
#pragma once

#include "core/memory.h"
#include "encode/file_writer.h"

#include <memory>
#include <string>
#include <vector>

namespace fbmdr {

uint32_t crc32_update(uint32_t crc, const void *data, size_t n);
uint32_t crc32_combine(uint32_t crc1, uint32_t crc2, uint64_t len2);

// Raw deflate of one slice. finish=false ends with a sync flush.
class Deflater {
public:
    explicit Deflater(int level);
    ~Deflater();
    void compress(const char *data, size_t n, bool finish, Buf &out);

private:
    void *comp_;
    int   level_;
};

class ZipWriter {
public:
    explicit ZipWriter(int level) : level_(level) {}

    void open(const std::string &path);
    // Start an entry. Data follows with write_slices / write_small.
    void begin_entry(const std::string &name);
    // Append already-compressed slices (from compress_slice) in order.
    void write_compressed(const Buf &compressed, uint32_t crc, uint64_t raw_len);
    // Convenience for small data: compress on this thread.
    void write_small(const char *data, size_t n);
    void end_entry();
    void close();

    uint64_t bytes_written() const { return out_.bytes_written(); }
    int      level() const { return level_; }

private:
    struct Entry {
        std::string name;
        uint64_t    offset;
        uint32_t    crc;
        uint64_t    csize;
        uint64_t    usize;
    };
    void put(const void *p, size_t n);
    void flush_buf();

    int                level_;
    FileWriter         out_;
    Buf                buf_;
    uint64_t           pos_ = 0;
    std::vector<Entry> entries_;
    bool               in_entry_ = false;
    Entry              cur_{};
    // Pending small data for the current entry (compressed at end_entry).
    Buf                pending_;
};

} // namespace fbmdr
