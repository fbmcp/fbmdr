// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Read-only memory mapped input files (llama.cpp style llama_mmap).
#pragma once

#include "core/common.h"

#include <string>

namespace fbmdr {

class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile();
    MappedFile(const MappedFile &)            = delete;
    MappedFile &operator=(const MappedFile &) = delete;

    // Throws Error on failure. Empty files map to data() == "" and size 0.
    void open(const std::string &path);
    void close();

    const char *data() const { return data_; }
    size_t      size() const { return size_; }

    // Tell the OS the range will not be needed again so its pages leave the
    // resident set (keeps RSS bounded on huge inputs). On POSIX the range is
    // mapped again from the file, which drops the old pages from this process
    // without touching the page cache. Only call it for ranges nobody reads.
    void release(size_t offset, size_t len);

    static size_t page_size();

private:
    const char *data_ = nullptr;
    size_t      size_ = 0;
#if defined(_WIN32)
    void *file_ = nullptr;
    void *map_  = nullptr;
#else
    int fd_ = -1;
#endif
};

} // namespace fbmdr
