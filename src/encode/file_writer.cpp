// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "encode/file_writer.h"

#include <cerrno>
#include <cstring>
#include <vector>

#if defined(_WIN32)
#  include <fcntl.h>
#  include <io.h>
#  define fb_open  _open
#  define fb_write _write
#  define fb_close _close
#else
#  include <fcntl.h>
#  include <sys/uio.h>
#  include <unistd.h>
#  define fb_open  ::open
#  define fb_write ::write
#  define fb_close ::close
#endif

namespace fbmdr {

FileWriter::~FileWriter() {
    try {
        close();
    } catch (...) {
    }
}

void FileWriter::open(const std::string &path, bool append) {
    close();
    path_    = path;
    written_ = 0;
    if (path == "-") {
        fd_  = 1;
        own_ = false;
        return;
    }
    int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
#if defined(_WIN32)
    flags |= O_BINARY;
#endif
    fd_ = fb_open(path.c_str(), flags, 0644);
    if (fd_ < 0) fail(FBMDR_ERR_IO, "cannot open output file '" + path + "': " + std::strerror(errno));
    own_ = true;
}

void FileWriter::write(const void *p, size_t n) {
    const char *c = (const char *)p;
    while (n > 0) {
        size_t chunk = n > (1u << 30) ? (1u << 30) : n;
        auto   w     = fb_write(fd_, c, (unsigned)chunk);
        if (w < 0) {
            if (errno == EINTR) continue;
            fail(FBMDR_ERR_IO, "write failed on '" + path_ + "': " + std::strerror(errno));
        }
        c += w;
        n -= (size_t)w;
        written_ += (uint64_t)w;
    }
}

void FileWriter::write_bufs(Buf *const *bufs, size_t n) {
#if defined(_WIN32)
    for (size_t i = 0; i < n; ++i) write(bufs[i]->data(), bufs[i]->size());
#else
    std::vector<struct iovec> iov;
    iov.reserve(n);
    for (size_t i = 0; i < n; ++i)
        if (bufs[i]->size()) iov.push_back({bufs[i]->data(), bufs[i]->size()});
    size_t idx = 0;
    while (idx < iov.size()) {
        int     cnt = (int)std::min<size_t>(iov.size() - idx, 512);
        ssize_t w   = ::writev(fd_, &iov[idx], cnt);
        if (w < 0) {
            if (errno == EINTR) continue;
            fail(FBMDR_ERR_IO, "write failed on '" + path_ + "': " + std::strerror(errno));
        }
        written_ += (uint64_t)w;
        size_t left = (size_t)w;
        while (idx < iov.size() && left >= iov[idx].iov_len) left -= iov[idx++].iov_len;
        if (idx < iov.size() && left) {
            iov[idx].iov_base = (char *)iov[idx].iov_base + left;
            iov[idx].iov_len -= left;
        }
    }
#endif
}

void FileWriter::close() {
    if (fd_ >= 0 && own_) {
        if (fb_close(fd_) != 0) {
            fd_ = -1;
            fail(FBMDR_ERR_IO, "close failed on '" + path_ + "'");
        }
    }
    fd_  = -1;
    own_ = false;
}

} // namespace fbmdr
