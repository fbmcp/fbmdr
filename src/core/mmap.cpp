// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "core/mmap.h"

#include <cerrno>
#include <cstring>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace fbmdr {

MappedFile::~MappedFile() { close(); }

size_t MappedFile::page_size() {
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwAllocationGranularity;
#else
    return (size_t)sysconf(_SC_PAGESIZE);
#endif
}

#if defined(_WIN32)

void MappedFile::open(const std::string &path) {
    close();
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) fail(FBMDR_ERR_NOT_FOUND, "cannot open input file: " + path);
    LARGE_INTEGER sz;
    GetFileSizeEx(f, &sz);
    size_ = (size_t)sz.QuadPart;
    file_ = f;
    if (size_ == 0) {
        data_ = "";
        return;
    }
    HANDLE m = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!m) fail(FBMDR_ERR_IO, "cannot map input file: " + path);
    map_  = m;
    data_ = (const char *)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    if (!data_) fail(FBMDR_ERR_IO, "cannot map input file: " + path);
}

void MappedFile::close() {
    if (data_ && size_) UnmapViewOfFile(data_);
    if (map_) CloseHandle((HANDLE)map_);
    if (file_) CloseHandle((HANDLE)file_);
    data_ = nullptr, size_ = 0, map_ = file_ = nullptr;
}

void MappedFile::release(size_t, size_t) {}

#else

void MappedFile::open(const std::string &path) {
    close();
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) fail(errno == ENOENT ? FBMDR_ERR_NOT_FOUND : FBMDR_ERR_IO, "cannot open input file '" + path + "': " + std::strerror(errno));
    struct stat st;
    if (fstat(fd, &st) != 0) {
        ::close(fd);
        fail(FBMDR_ERR_IO, "cannot stat input file: " + path);
    }
    size_ = (size_t)st.st_size;
    if (size_ == 0) {
        ::close(fd);
        data_ = "";
        return;
    }
    void *p = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) {
        ::close(fd);
        size_ = 0;
        fail(FBMDR_ERR_IO, "cannot mmap input file '" + path + "': " + std::strerror(errno));
    }
    fd_   = fd;
    data_ = (const char *)p;
    madvise(p, size_, MADV_SEQUENTIAL);
    madvise(p, size_ < (64u << 20) ? size_ : (64u << 20), MADV_WILLNEED);
}

void MappedFile::close() {
    if (data_ && size_) munmap((void *)data_, size_);
    if (fd_ >= 0) ::close(fd_);
    fd_   = -1;
    data_ = nullptr, size_ = 0;
}

void MappedFile::release(size_t offset, size_t len) {
    if (!data_ || !size_ || fd_ < 0) return;
    size_t ps    = page_size();
    size_t begin = align_up(offset, ps);
    size_t end   = (offset + len) / ps * ps;
    if (end > size_) end = size_ / ps * ps;
    if (end <= begin) return;
    void *addr = (void *)(data_ + begin);
    madvise(addr, end - begin, MADV_DONTNEED);
    // Replace the range with a fresh mapping of the same file bytes.
    void *r = mmap(addr, end - begin, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd_, (off_t)begin);
    if (r != MAP_FAILED) madvise(addr, end - begin, MADV_SEQUENTIAL);
}

#endif

} // namespace fbmdr
