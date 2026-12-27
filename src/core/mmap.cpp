// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "core/mmap.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace fbmdr {

MappedFile::~MappedFile() { close(); }

size_t MappedFile::page_size() { return (size_t)sysconf(_SC_PAGESIZE); }

void MappedFile::open(const std::string& path) {
  close();
  int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0)
    fail(errno == ENOENT ? FBMDR_ERR_NOT_FOUND : FBMDR_ERR_IO,
         "cannot open input file '" + path + "': " + std::strerror(errno));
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
  void* p = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
  if (p == MAP_FAILED) {
    ::close(fd);
    size_ = 0;
    fail(FBMDR_ERR_IO,
         "cannot mmap input file '" + path + "': " + std::strerror(errno));
  }
  fd_ = fd;
  data_ = (const char*)p;
  madvise(p, size_, MADV_SEQUENTIAL);
  madvise(p, size_ < (64u << 20) ? size_ : (64u << 20), MADV_WILLNEED);
}

void MappedFile::close() {
  if (data_ && size_) munmap((void*)data_, size_);
  if (fd_ >= 0) ::close(fd_);
  fd_ = -1;
  data_ = nullptr, size_ = 0;
}

void MappedFile::release(size_t offset, size_t len) {
  if (!data_ || !size_ || fd_ < 0) return;
  size_t ps = page_size();
  size_t begin = align_up(offset, ps);
  size_t end = (offset + len) / ps * ps;
  if (end > size_) end = size_ / ps * ps;
  if (end <= begin) return;
  void* addr = (void*)(data_ + begin);
  madvise(addr, end - begin, MADV_DONTNEED);
  // Replace the range with a fresh mapping of the same file bytes.
  void* r = mmap(addr, end - begin, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd_,
                 (off_t)begin);
  if (r != MAP_FAILED) madvise(addr, end - begin, MADV_SEQUENTIAL);
}

}  // namespace fbmdr
