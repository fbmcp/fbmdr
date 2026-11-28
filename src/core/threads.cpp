// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "core/threads.h"

namespace fbmdr {

ThreadPool::ThreadPool(unsigned threads) {
    workers_.reserve(threads);
    for (unsigned i = 0; i < threads; ++i) workers_.emplace_back([this, i] { run(i); });
}

ThreadPool::~ThreadPool() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    for (auto &t : workers_) t.join();
}

unsigned ThreadPool::default_threads() {
    unsigned n = std::thread::hardware_concurrency();
    return n ? n : 4;
}

void ThreadPool::submit(std::function<void()> task) {
    if (workers_.empty()) { // no workers: run inline
        task();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        tasks_.push_back(std::move(task));
    }
    cv_.notify_one();
}

void ThreadPool::run(unsigned) {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [&] { return stop_ || !tasks_.empty(); });
            if (tasks_.empty()) return; // stop_ and drained
            task = std::move(tasks_.front());
            tasks_.pop_front();
        }
        task();
    }
}

namespace {
struct ParallelJob {
    std::atomic<uint64_t>                                       next{0};
    std::atomic<uint64_t>                                       done{0};
    uint64_t                                                    n     = 0;
    uint64_t                                                    chunk = 0;
    uint64_t                                                    nchunks = 0;
    const std::function<void(uint64_t, uint64_t, unsigned)>    *fn    = nullptr;
    std::mutex                                                  mu;
    std::condition_variable                                     cv;

    // Returns after no chunk is left to claim.
    void work(unsigned worker) {
        for (;;) {
            uint64_t c = next.fetch_add(1, std::memory_order_relaxed);
            if (c >= nchunks) return;
            uint64_t b = c * chunk, e = b + chunk < n ? b + chunk : n;
            (*fn)(b, e, worker);
            if (done.fetch_add(1, std::memory_order_acq_rel) + 1 == nchunks) {
                std::lock_guard<std::mutex> lock(mu);
                cv.notify_all();
            }
        }
    }
};
} // namespace

void ThreadPool::parallel_for(uint64_t n, uint64_t grain, const std::function<void(uint64_t, uint64_t, unsigned)> &fn) {
    if (n == 0) return;
    unsigned parts = size() + 1;
    if (grain == 0) grain = 1;
    uint64_t chunk = (n + parts - 1) / parts;
    if (chunk < grain) chunk = grain;
    uint64_t nchunks = (n + chunk - 1) / chunk;
    if (nchunks <= 1 || workers_.empty()) {
        fn(0, n, size());
        return;
    }
    auto job     = std::make_shared<ParallelJob>();
    job->n       = n;
    job->chunk   = chunk;
    job->nchunks = nchunks;
    job->fn      = &fn;
    unsigned helpers = (unsigned)std::min<uint64_t>(nchunks - 1, size());
    for (unsigned i = 0; i < helpers; ++i) {
        // Helpers keep the job alive via shared_ptr; fn is only touched while
        // chunks remain, and the caller waits for all chunks below.
        submit([job, i] { job->work(i); });
    }
    job->work(size());
    std::unique_lock<std::mutex> lock(job->mu);
    job->cv.wait(lock, [&] { return job->done.load(std::memory_order_acquire) == job->nchunks; });
}

} // namespace fbmdr
