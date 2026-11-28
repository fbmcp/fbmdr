// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Thread pool and small synchronization primitives.
//
// The pool runs pipeline tasks (parsing chunks) and parallel_for jobs (for
// example parallel encoding inside a reporter). A thread that calls
// parallel_for also works on its own job, so it can never deadlock waiting for
// busy workers.
#pragma once

#include "core/common.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace fbmdr {

class ThreadPool {
public:
    explicit ThreadPool(unsigned threads);
    ~ThreadPool();
    ThreadPool(const ThreadPool &)            = delete;
    ThreadPool &operator=(const ThreadPool &) = delete;

    unsigned size() const { return (unsigned)workers_.size(); }

    void submit(std::function<void()> task);

    // Run fn(begin, end, worker) over [0, n) in chunks of at least `grain`
    // items and wait. worker ids are in [0, size()] (the caller uses size()).
    void parallel_for(uint64_t n, uint64_t grain, const std::function<void(uint64_t, uint64_t, unsigned)> &fn);

    static unsigned default_threads();

private:
    void run(unsigned id);

    std::vector<std::thread>          workers_;
    std::deque<std::function<void()>> tasks_;
    std::mutex                        mu_;
    std::condition_variable           cv_;
    bool                              stop_ = false;
};

// Counting semaphore (C++17 has none).
class Semaphore {
public:
    explicit Semaphore(int64_t n) : count_(n) {}
    void acquire() {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&] { return count_ > 0; });
        --count_;
    }
    void release() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            ++count_;
        }
        cv_.notify_one();
    }

private:
    std::mutex              mu_;
    std::condition_variable cv_;
    int64_t                 count_;
};

// Unbounded multi-producer / single-consumer queue with close().
// Memory is bounded by the pipeline's in-flight chunk tokens, not here.
template <typename T> class Queue {
public:
    void push(T v) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            q_.push_back(std::move(v));
        }
        cv_.notify_one();
    }
    // Returns false when closed and empty.
    bool pop(T *out) {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&] { return !q_.empty() || closed_; });
        if (q_.empty()) return false;
        *out = std::move(q_.front());
        q_.pop_front();
        return true;
    }
    void close() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            closed_ = true;
        }
        cv_.notify_all();
    }

private:
    std::mutex              mu_;
    std::condition_variable cv_;
    std::deque<T>           q_;
    bool                    closed_ = false;
};

// Waits until a counter returns to zero.
class WaitGroup {
public:
    void add(int64_t n = 1) {
        std::lock_guard<std::mutex> lock(mu_);
        n_ += n;
    }
    void done() {
        std::lock_guard<std::mutex> lock(mu_);
        if (--n_ == 0) cv_.notify_all();
    }
    void wait() {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&] { return n_ == 0; });
    }

private:
    std::mutex              mu_;
    std::condition_variable cv_;
    int64_t                 n_ = 0;
};

} // namespace fbmdr
