// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// The fbmdr_host_api table handed to every reporter.
#pragma once

#include <mutex>
#include <string>

#include "core/common.h"

namespace fbmdr {

class ThreadPool;

const fbmdr_host_api* host_api();

// What fbmdr_reporter_init::host_ctx points to.
struct ReporterHostCtx {
  std::mutex mu;
  std::string error;

  std::string take_error() {
    std::lock_guard<std::mutex> lock(mu);
    std::string e = error;
    error.clear();
    return e;
  }
};

// host->parallel_for uses the pool bound to the calling thread (reporter
// threads bind the pipeline pool). Without one it runs inline.
class ScopedPool {
 public:
  explicit ScopedPool(ThreadPool* p);
  ~ScopedPool();

 private:
  ThreadPool* prev_;
};

// Defined in http_client.cpp.
fbmdr_status http_request_blocking(const fbmdr_http_request* req,
                                   fbmdr_http_response* resp);

}  // namespace fbmdr
