// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// The reporting pipeline.
//
//   input (mmap / buffer / stream)
//     -> producer: finds record boundaries, cuts chunks       (caller thread)
//     -> workers:  map records of a chunk into batches        (thread pool)
//     -> ordered dispatch: batches in input order to every reporter
//     -> one thread per reporter calls write_batch
//
// Memory is bounded by a fixed number of in-flight chunk tokens: the producer
// blocks when all are in use and a token comes back only when every reporter
// is done with every batch of that chunk.
#pragma once

#include "batch.h"
#include "config.h"
#include "core/mmap.h"
#include "core/threads.h"
#include "host_api.h"
#include "registry.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct fbmdr_stats;

namespace fbmdr {

class Pipeline {
public:
    Pipeline(const Config &cfg, Registry &reg, std::atomic<bool> *external_cancel, const std::string &base_dir);
    ~Pipeline();

    // Create reporter instances and their threads. Throws Error.
    void start();

    // Process a complete input. map (optional) enables page release.
    void process_buffer(const char *data, size_t len, std::shared_ptr<void> keep, MappedFile *map);

    // Streaming input.
    void stream_feed(const char *data, size_t len);
    void stream_end();

    // Wait for everything, close reporters, fill stats. Returns the first
    // error (message in *err).
    fbmdr_status finish(fbmdr_stats *stats, std::string *err);

    // Record an error (first one wins) and stop the pipeline.
    void set_error(fbmdr_status st, const std::string &msg);
    bool stopped() const;

private:
    struct Chunk;
    struct ReporterInst;

    InputFormat resolve_format(const char *p, const char *end, bool final, bool *decided);
    void        produce_ndjson(const char *data, size_t len, uint64_t abs_offset, const std::shared_ptr<void> &keep);
    void        produce_spans(std::vector<Span> &spans, const char *seg, uint64_t abs_offset, const std::shared_ptr<void> &keep, bool force);
    void        submit(Chunk *c);
    uint64_t    batch_capacity(uint64_t bytes) const;
    void        parse_chunk(Chunk *c);
    void        on_record(Chunk *c, const char *b, const char *e, RecordMapper &m, Batch *&batch, uint64_t &records);
    void        complete_chunk(Chunk *c);
    void        deliver(Chunk *c);
    void        drop_chunk_ref(Chunk *c);
    void        chunk_done(Chunk *c);
    static void batch_released(Batch *b, void *owner);
    void        reporter_loop(ReporterInst *r);
    void        process_stream(bool final);
    std::unique_ptr<RecordMapper> take_mapper();
    void                          give_mapper(std::unique_ptr<RecordMapper> m);

    const Config       &cfg_;
    Registry           &reg_;
    std::atomic<bool>  *ext_cancel_;
    std::string         base_dir_;
    unsigned            threads_ = 1;
    std::unique_ptr<ThreadPool> pool_;
    BatchPool           batches_;
    std::unique_ptr<Semaphore> tokens_;
    WaitGroup           inflight_;  // chunks not yet fully released
    WaitGroup           delivered_; // chunks not yet handed to reporters

    std::vector<std::unique_ptr<ReporterInst>> reporters_;

    // Ordered dispatch.
    std::mutex                  dispatch_mu_;
    std::map<uint64_t, Chunk *> ready_;
    uint64_t                    next_seq_     = 0;
    uint64_t                    submit_seq_   = 0;
    uint64_t                    batch_index_  = 0;
    uint64_t                    row_index_    = 0;

    // Page release for mmapped input.
    MappedFile                      *map_ = nullptr;
    std::mutex                       release_mu_;
    std::map<uint64_t, uint64_t>     released_;
    uint64_t                         released_upto_ = 0;
    uint64_t                         advised_upto_  = 0;

    // Mapper pool (one mapper per concurrent worker).
    std::mutex                                 mapper_mu_;
    std::vector<std::unique_ptr<RecordMapper>> mappers_;

    // Errors.
    mutable std::mutex err_mu_;
    fbmdr_status       status_ = FBMDR_OK;
    std::string        error_;
    std::atomic<bool>  stop_{false};

    // Stats.
    std::atomic<uint64_t> avg_record_bytes_{0}; // running estimate (x16 fixed point)
    std::atomic<uint64_t> bytes_in_{0}, records_in_{0}, rows_out_{0}, rejected_{0}, nbatches_{0}, logged_errors_{0};

    // Streaming state.
    Buf            staging_;
    bool           fmt_decided_ = false;
    InputFormat    fmt_         = InputFormat::Json;
    bool           nav_done_    = false;
    bool           whole_doc_   = false;
    bool           stream_done_ = false;
    uint64_t       stream_abs_  = 0; // absolute offset of staging_[0]
    size_t         process_at_  = 0;
    ElementScanner scanner_;
};

} // namespace fbmdr
