// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Buffered, large-block file output with writev.
#pragma once

#include "core/memory.h"

#include <string>

namespace fbmdr {

class FileWriter {
public:
    FileWriter() = default;
    ~FileWriter();
    FileWriter(const FileWriter &)            = delete;
    FileWriter &operator=(const FileWriter &) = delete;

    // "-" means stdout. append=true keeps existing content. Throws Error.
    void open(const std::string &path, bool append = false);
    void write(const void *p, size_t n);
    // Write several buffers with one syscall when possible.
    void write_bufs(Buf *const *bufs, size_t n);
    void close();

    uint64_t bytes_written() const { return written_; }
    const std::string &path() const { return path_; }

private:
    int         fd_      = -1;
    bool        own_     = false;
    uint64_t    written_ = 0;
    std::string path_;
};

} // namespace fbmdr
