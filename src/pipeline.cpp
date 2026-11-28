// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "pipeline.h"

#include "core/log.h"
#include "core/simd.h"
#include "fbmdr.h"
#include "json/mapper.h"
#include "json/splitter.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace fbmdr {

struct Pipeline::Chunk {
    uint64_t              seq = 0;
    std::shared_ptr<void> keep;
    const char           *seg        = nullptr; // segment start (for offsets)
    uint64_t              seg_offset = 0;       // absolute offset of seg
    // NDJSON: a byte range of whole lines. JSON: record spans.
    bool                  ndjson = false;
    const char           *begin  = nullptr;
    const char           *end    = nullptr;
    std::vector<Span>     spans;
    std::vector<Batch *>  out;
    std::atomic<int>      pending{0};
};

struct Pipeline::ReporterInst {
    const ReporterSpec          *spec  = nullptr;
    const fbmdr_reporter_vtable *vt    = nullptr;
    void                        *state = nullptr;
    ReporterHostCtx              hctx;
    fbmdr_reporter_init          init{};
    Queue<Batch *>               queue;
    std::thread                  thread;
    std::atomic<bool>            failed{false};
    fbmdr_reporter_stats         stats{};
};

namespace {
std::string resolve_path(const std::string &base_dir, const std::string &p) {
    if (p.empty() || base_dir.empty() || p[0] == '/' || p[0] == '\\' || (p.size() > 1 && p[1] == ':')) return p;
    return base_dir + "/" + p;
}
} // namespace

Pipeline::Pipeline(const Config &cfg, Registry &reg, std::atomic<bool> *external_cancel, const std::string &base_dir)
    : cfg_(cfg), reg_(reg), ext_cancel_(external_cancel), base_dir_(base_dir) {
    threads_ = cfg.runtime.threads ? cfg.runtime.threads : ThreadPool::default_threads();
    if (threads_ < 1) threads_ = 1;
    // Workers parse; the caller thread produces. Reporters have own threads.
    pool_ = std::make_unique<ThreadPool>(threads_);

    uint64_t per_chunk = cfg.runtime.chunk_bytes * 3; // input pages + batch + encoded output
    uint64_t tokens    = cfg.runtime.memory_budget / (per_chunk ? per_chunk : 1);
    tokens             = std::max<uint64_t>(2, std::min<uint64_t>(tokens, 4ull * threads_ + 4));
    tokens_            = std::make_unique<Semaphore>((int64_t)tokens);
    FBMDR_LOG_DEBUG("pipeline: %u threads, %llu in-flight chunks of %llu KiB", threads_, (unsigned long long)tokens,
                    (unsigned long long)(cfg.runtime.chunk_bytes >> 10));
}

Pipeline::~Pipeline() {
    // finish() normally joins everything; this is the safety net.
    for (auto &r : reporters_) {
        r->queue.close();
        if (r->thread.joinable()) r->thread.join();
        if (r->state) r->vt->destroy(r->state);
    }
}

bool Pipeline::stopped() const {
    return stop_.load(std::memory_order_relaxed) || (ext_cancel_ && ext_cancel_->load(std::memory_order_relaxed));
}

void Pipeline::set_error(fbmdr_status st, const std::string &msg) {
    {
        std::lock_guard<std::mutex> lock(err_mu_);
        if (status_ == FBMDR_OK) {
            status_ = st;
            error_  = msg;
        }
    }
    stop_.store(true, std::memory_order_relaxed);
}

// ------------------------------------------------------------- reporters

void Pipeline::start() {
    for (const std::string &d : cfg_.runtime.plugin_dirs) reg_.load_dir(resolve_path(base_dir_, d));
    const Schema &schema = cfg_.input.schema;
    for (const ReporterSpec &spec : cfg_.reporters) {
        if (!spec.plugin.empty()) reg_.load_plugin(resolve_path(base_dir_, spec.plugin));
        const fbmdr_reporter_vtable *vt = reg_.find(spec.type);
        if (!vt) {
            std::string known;
            for (size_t i = 0; i < reg_.size(); ++i) known += (i ? ", " : "") + reg_.name(i);
            fail(FBMDR_ERR_NOT_FOUND, "unknown reporter type '" + spec.type + "' (known: " + known + ")");
        }
        auto r                   = std::make_unique<ReporterInst>();
        r->spec                  = &spec;
        r->vt                    = vt;
        r->init.struct_size      = sizeof(fbmdr_reporter_init);
        r->init.host             = host_api();
        r->init.host_ctx         = &r->hctx;
        r->init.type             = spec.type.c_str();
        r->init.options_json     = spec.options_json.c_str();
        r->init.options_json_len = spec.options_json.size();
        r->init.options          = (const fbmdr_options *)&spec.options;
        r->init.num_fields       = (uint32_t)schema.c_fields.size();
        r->init.fields           = schema.c_fields.data();
        r->init.num_threads      = threads_;
        r->init.user_data        = vt->user_data;
        fbmdr_status st;
        {
            ScopedPool sp(pool_.get());
            st = vt->create(&r->init, &r->state);
        }
        if (st != FBMDR_OK) {
            std::string e = r->hctx.take_error();
            if (r->state) vt->destroy(r->state), r->state = nullptr;
            fail(st, "reporter '" + spec.label + "' (" + spec.type + "): " + (e.empty() ? fbmdr_status_str(st) : e));
        }
        reporters_.push_back(std::move(r));
    }
    for (auto &r : reporters_) {
        ReporterInst *rp = r.get();
        rp->thread       = std::thread([this, rp] { reporter_loop(rp); });
    }
}

void Pipeline::reporter_loop(ReporterInst *r) {
    ScopedPool sp(pool_.get());
    Batch     *b = nullptr;
    while (r->queue.pop(&b)) {
        if (!r->failed.load(std::memory_order_relaxed) && !stopped()) {
            fbmdr_status st = r->vt->write_batch(r->state, &b->pub);
            if (st != FBMDR_OK) {
                r->failed = true;
                std::string e = r->hctx.take_error();
                set_error(st, "reporter '" + r->spec->label + "' (" + r->spec->type + "): " + (e.empty() ? fbmdr_status_str(st) : e));
            }
        }
        b->release();
    }
}

// ------------------------------------------------------------- mappers

std::unique_ptr<RecordMapper> Pipeline::take_mapper() {
    {
        std::lock_guard<std::mutex> lock(mapper_mu_);
        if (!mappers_.empty()) {
            auto m = std::move(mappers_.back());
            mappers_.pop_back();
            return m;
        }
    }
    return std::make_unique<RecordMapper>(cfg_.input.schema, cfg_.runtime.on_row_error);
}

void Pipeline::give_mapper(std::unique_ptr<RecordMapper> m) {
    std::lock_guard<std::mutex> lock(mapper_mu_);
    mappers_.push_back(std::move(m));
}

// ------------------------------------------------------------- chunks

void Pipeline::submit(Chunk *c) {
    tokens_->acquire();
    inflight_.add();
    delivered_.add();
    c->seq = submit_seq_++;
    pool_->submit([this, c] { parse_chunk(c); });
}

// Rows to reserve for a batch that will hold about `bytes` of input. Batches
// are preallocated, so guessing too high wastes memory and too low only
// creates an extra batch.
uint64_t Pipeline::batch_capacity(uint64_t bytes) const {
    uint64_t avg16 = avg_record_bytes_.load(std::memory_order_relaxed);
    uint64_t avg   = avg16 ? std::max<uint64_t>(avg16 / 16, 1) : 48;
    uint64_t est   = bytes / avg + bytes / avg / 8 + 64;
    return std::max<uint64_t>(64, std::min<uint64_t>(est, cfg_.runtime.batch_rows));
}

void Pipeline::on_record(Chunk *c, const char *b, const char *e, RecordMapper &m, Batch *&batch, uint64_t &records) {
    ++records;
    if (batch->rows == batch->capacity) {
        batch->finish();
        c->out.push_back(batch);
        uint64_t left = c->ndjson ? (uint64_t)(c->end - e) : 0;
        uint64_t cap  = c->ndjson ? batch_capacity(left) : std::min<uint64_t>(cfg_.runtime.batch_rows, c->spans.size());
        batch         = batches_.acquire(cfg_.input.schema, cap);
    }
    std::string          err;
    RecordMapper::Result r = m.map(b, e, *batch, &err);
    if (r == RecordMapper::Ok) return;
    uint64_t off = c->seg_offset + (uint64_t)(b - c->seg);
    if (cfg_.runtime.on_row_error == RowErrorPolicy::Fail) {
        set_error(r == RecordMapper::ParseError ? FBMDR_ERR_PARSE : FBMDR_ERR_TYPE,
                  "record at byte " + std::to_string(off) + ": " + err);
        return;
    }
    rejected_.fetch_add(1, std::memory_order_relaxed);
    if (logged_errors_.fetch_add(1, std::memory_order_relaxed) < cfg_.runtime.max_error_logs)
        FBMDR_LOG_WARN("skipping record at byte %llu: %s", (unsigned long long)off, err.c_str());
}

void Pipeline::parse_chunk(Chunk *c) {
    if (!stopped()) {
        try {
            auto     mapper  = take_mapper();
            uint64_t cap     = c->ndjson ? batch_capacity((uint64_t)(c->end - c->begin))
                                     : std::min<uint64_t>(cfg_.runtime.batch_rows, std::max<size_t>(c->spans.size(), 1));
            Batch   *batch   = batches_.acquire(cfg_.input.schema, cap);
            uint64_t records = 0;
            if (c->ndjson) {
                const RecordsPath &rp = cfg_.input.records;
                const char        *p  = c->begin;
                ElementScanner     sc;
                while (p < c->end && !stopped()) {
                    const char *nl   = simd::find_newline(p, c->end);
                    const char *lb   = simd::skip_ws(p, nl);
                    const char *le   = nl;
                    while (le > lb && simd::is_ws(le[-1])) --le;
                    p = nl < c->end ? nl + 1 : nl;
                    if (lb == le) continue;
                    if (rp.mode == RecordsPath::Whole || (rp.mode == RecordsPath::Auto && *lb != '[')) {
                        on_record(c, lb, le, *mapper, batch, records);
                        continue;
                    }
                    const char *body = nullptr;
                    NavResult   nr   = navigate(rp, lb, le, &body);
                    if (nr == NavResult::FoundArray) {
                        sc.reset();
                        ScanStatus st;
                        sc.scan(body, le, [&](const char *eb, const char *ee) { on_record(c, eb, ee, *mapper, batch, records); }, &st);
                        if (!sc.done()) nr = NavResult::Error;
                    } else if (nr == NavResult::Whole) {
                        on_record(c, lb, le, *mapper, batch, records);
                    }
                    if (nr == NavResult::Error || nr == NavResult::Incomplete) {
                        uint64_t off = c->seg_offset + (uint64_t)(lb - c->seg);
                        if (cfg_.runtime.on_row_error == RowErrorPolicy::Fail) {
                            set_error(FBMDR_ERR_PARSE, "malformed JSON line at byte " + std::to_string(off));
                        } else {
                            rejected_.fetch_add(1, std::memory_order_relaxed);
                            if (logged_errors_.fetch_add(1, std::memory_order_relaxed) < cfg_.runtime.max_error_logs)
                                FBMDR_LOG_WARN("skipping malformed JSON line at byte %llu", (unsigned long long)off);
                        }
                    }
                }
            } else {
                for (const Span &s : c->spans) {
                    if (stopped()) break;
                    on_record(c, s.ptr, s.ptr + s.len, *mapper, batch, records);
                }
            }
            if (batch->rows > 0) {
                batch->finish();
                c->out.push_back(batch);
            } else {
                batches_.recycle(batch);
            }
            records_in_.fetch_add(records, std::memory_order_relaxed);
            if (c->ndjson && records) {
                uint64_t a = (uint64_t)(c->end - c->begin) * 16 / records;
                uint64_t o = avg_record_bytes_.load(std::memory_order_relaxed);
                avg_record_bytes_.store(o ? (o * 3 + a) / 4 : a, std::memory_order_relaxed);
            }
            give_mapper(std::move(mapper));
        } catch (const Error &e) {
            set_error(e.status(), e.what());
        } catch (const std::exception &e) {
            set_error(FBMDR_ERR_INTERNAL, e.what());
        }
    }
    complete_chunk(c);
}

// The dispatching worker holds one reference on every chunk it delivers and
// drops it only after it has left the dispatch loop. Otherwise a fast
// reporter could finish the last chunk (letting finish() return and the
// pipeline be destroyed) while this thread still touches pipeline state.
void Pipeline::complete_chunk(Chunk *c) {
    std::vector<Chunk *> delivered;
    {
        std::lock_guard<std::mutex> lock(dispatch_mu_);
        if (!cfg_.runtime.preserve_order) {
            deliver(c);
            delivered.push_back(c);
        } else {
            ready_[c->seq] = c;
            for (auto it = ready_.find(next_seq_); it != ready_.end(); it = ready_.find(next_seq_)) {
                Chunk *r = it->second;
                ready_.erase(it);
                ++next_seq_;
                deliver(r);
                delivered.push_back(r);
            }
        }
    }
    // Our chunk references keep the pipeline alive until the loop below ends.
    for (size_t i = 0; i < delivered.size(); ++i) delivered_.done();
    for (Chunk *d : delivered) drop_chunk_ref(d);
}

void Pipeline::drop_chunk_ref(Chunk *c) {
    if (c->pending.fetch_sub(1, std::memory_order_acq_rel) == 1) chunk_done(c);
}

// Called with dispatch_mu_ held. Sets pending = batches + 1 (the caller's
// reference, dropped with drop_chunk_ref).
void Pipeline::deliver(Chunk *c) {
    if (c->out.empty() || reporters_.empty() || stopped()) {
        for (Batch *b : c->out) batches_.recycle(b);
        c->out.clear();
        c->pending.store(1, std::memory_order_relaxed);
        return;
    }
    c->pending.store((int)c->out.size() + 1, std::memory_order_relaxed);
    const int nrep = (int)reporters_.size();
    for (Batch *b : c->out) {
        b->pub.index     = batch_index_++;
        b->pub.first_row = row_index_;
        row_index_ += b->rows;
        rows_out_.fetch_add(b->rows, std::memory_order_relaxed);
        nbatches_.fetch_add(1, std::memory_order_relaxed);
        b->on_release = &Pipeline::batch_released;
        b->owner      = this;
        b->chunk      = c;
        b->refs.store(nrep, std::memory_order_relaxed);
    }
    for (Batch *b : c->out)
        for (auto &r : reporters_) r->queue.push(b);
}

void Pipeline::batch_released(Batch *b, void *owner) {
    auto *self = (Pipeline *)owner;
    auto *c    = (Chunk *)b->chunk;
    self->batches_.recycle(b);
    self->drop_chunk_ref(c);
}

void Pipeline::chunk_done(Chunk *c) {
    bool has_range = c->ndjson ? c->end > c->begin : !c->spans.empty();
    if (map_ && has_range) {
        const char *base = map_->data();
        uint64_t    b    = c->ndjson ? (uint64_t)(c->begin - base) : (uint64_t)(c->spans.front().ptr - base);
        uint64_t    e    = c->ndjson ? (uint64_t)(c->end - base)
                                     : (uint64_t)(c->spans.back().ptr + c->spans.back().len - base);
        std::lock_guard<std::mutex> lock(release_mu_);
        released_[b] = e;
        // Advance over contiguous finished ranges (small gaps between JSON
        // records belong to the previous range).
        while (!released_.empty() && released_.begin()->first <= released_upto_ + 4096) {
            released_upto_ = std::max(released_upto_, released_.begin()->second);
            released_.erase(released_.begin());
        }
        if (released_upto_ > advised_upto_ + (8u << 20)) {
            map_->release(advised_upto_, released_upto_ - advised_upto_);
            advised_upto_ = released_upto_;
        }
    }
    delete c;
    tokens_->release();
    inflight_.done();
}

// ------------------------------------------------------------- producing

InputFormat Pipeline::resolve_format(const char *p, const char *end, bool final, bool *decided) {
    *decided = true;
    if (cfg_.input.format != InputFormat::Auto) return cfg_.input.format;
    // NDJSON if the first non-empty line holds exactly one complete value.
    p = simd::skip_ws(p, end);
    if (p == end) {
        *decided = final;
        return InputFormat::Json;
    }
    const char *nl = simd::find_newline(p, end);
    if (nl == end && !final) {
        if ((size_t)(end - p) < cfg_.runtime.chunk_bytes) *decided = false;
        return InputFormat::Json;
    }
    ScanStatus  st;
    const char *q = skip_value(p, nl, &st);
    if (st != ScanStatus::Ok) return InputFormat::Json;
    q = simd::skip_ws(q, nl);
    if (q != nl) return InputFormat::Json;
    if (nl == end) return InputFormat::Json; // single line document
    return InputFormat::Ndjson;
}

void Pipeline::produce_ndjson(const char *data, size_t len, uint64_t abs_offset, const std::shared_ptr<void> &keep) {
    if (avg_record_bytes_.load(std::memory_order_relaxed) == 0 && len > 0) {
        // Sample the line length once so the first batches are sized well.
        size_t      sample = std::min<size_t>(len, 256u << 10);
        const char *p = data, *end = data + sample;
        uint64_t    lines = 0;
        while ((p = simd::find_newline(p, end)) < end) ++lines, ++p;
        if (lines) avg_record_bytes_.store(sample * 16 / lines, std::memory_order_relaxed);
    }
    size_t pos = 0;
    while (pos < len && !stopped()) {
        size_t end = std::min<size_t>(pos + cfg_.runtime.chunk_bytes, len);
        if (end < len) {
            const char *nl = simd::find_newline(data + end, data + len);
            end            = nl < data + len ? (size_t)(nl - data) + 1 : len;
        }
        auto *c       = new Chunk();
        c->keep       = keep;
        c->seg        = data;
        c->seg_offset = abs_offset;
        c->ndjson     = true;
        c->begin      = data + pos;
        c->end        = data + end;
        submit(c);
        pos = end;
    }
}

// Cut spans into chunks; keeps a partially filled chunk unless force.
void Pipeline::produce_spans(std::vector<Span> &spans, const char *seg, uint64_t abs_offset, const std::shared_ptr<void> &keep,
                             bool force) {
    size_t i = 0;
    while (i < spans.size() && !stopped()) {
        size_t j = i, bytes = 0;
        while (j < spans.size() && j - i < cfg_.runtime.batch_rows && bytes < cfg_.runtime.chunk_bytes) bytes += spans[j++].len;
        if (j == spans.size() && !force && j - i < cfg_.runtime.batch_rows && bytes < cfg_.runtime.chunk_bytes) break;
        auto *c       = new Chunk();
        c->keep       = keep;
        c->seg        = seg;
        c->seg_offset = abs_offset;
        c->spans.assign(spans.begin() + (long)i, spans.begin() + (long)j);
        submit(c);
        i = j;
    }
    spans.erase(spans.begin(), spans.begin() + (long)i);
}

void Pipeline::process_buffer(const char *data, size_t len, std::shared_ptr<void> keep, MappedFile *map) {
    map_ = map;
    bytes_in_.fetch_add(len, std::memory_order_relaxed);
    bool        decided;
    InputFormat fmt = resolve_format(data, data + len, true, &decided);
    if (fmt == InputFormat::Ndjson) {
        produce_ndjson(data, len, 0, keep);
        return;
    }
    const char *end  = data + len;
    const char *body = nullptr;
    NavResult   nr   = navigate(cfg_.input.records, data, end, &body);
    switch (nr) {
    case NavResult::Whole: {
        const char *e = end;
        while (e > body && simd::is_ws(e[-1])) --e;
        std::vector<Span> spans{Span{body, (size_t)(e - body)}};
        produce_spans(spans, data, 0, keep, true);
        return;
    }
    case NavResult::NotFound:
        FBMDR_LOG_WARN("input.records path '%s' not found in the input; no records", cfg_.input.records_text.c_str());
        return;
    case NavResult::Incomplete:
        if (simd::skip_ws(data, end) == end) return; // empty input
        set_error(FBMDR_ERR_PARSE, "unexpected end of input before the records array");
        return;
    case NavResult::Error: set_error(FBMDR_ERR_PARSE, "malformed JSON before the records array"); return;
    case NavResult::FoundArray: break;
    }
    ElementScanner    sc;
    std::vector<Span> spans;
    spans.reserve(std::min<uint64_t>(cfg_.runtime.batch_rows, 1u << 16));
    ScanStatus  st;
    const char *p = body;
    while (!stopped()) {
        // Scan a window at a time so chunks start flowing to workers early.
        const char *wend = (size_t)(end - p) > cfg_.runtime.chunk_bytes ? p + cfg_.runtime.chunk_bytes : end;
        const char *q    = sc.scan(p, wend, [&](const char *b, const char *e) { spans.push_back(Span{b, (size_t)(e - b)}); }, &st);
        if (st == ScanStatus::Error) {
            set_error(FBMDR_ERR_PARSE, "malformed JSON in the records array at byte " + std::to_string(q - data));
            return;
        }
        produce_spans(spans, data, 0, keep, false);
        if (sc.done()) break;
        if (st == ScanStatus::Incomplete) {
            if (wend == end) {
                set_error(FBMDR_ERR_PARSE, "unexpected end of input inside the records array");
                return;
            }
            if (q == p) wend = end; // a record larger than the window: scan to the end
            if (q == p) {
                q = sc.scan(p, end, [&](const char *b, const char *e) { spans.push_back(Span{b, (size_t)(e - b)}); }, &st);
                if (st == ScanStatus::Error) {
                    set_error(FBMDR_ERR_PARSE, "malformed JSON in the records array at byte " + std::to_string(q - data));
                    return;
                }
                if (!sc.done() && st == ScanStatus::Incomplete) {
                    set_error(FBMDR_ERR_PARSE, "unexpected end of input inside the records array");
                    return;
                }
            }
        }
        p = q;
    }
    produce_spans(spans, data, 0, keep, true);
}

// ------------------------------------------------------------- streaming

void Pipeline::stream_feed(const char *data, size_t len) {
    if (stopped() || stream_done_) return;
    bytes_in_.fetch_add(len, std::memory_order_relaxed);
    staging_.append(data, len);
    if (process_at_ == 0) process_at_ = cfg_.runtime.chunk_bytes;
    if (staging_.size() >= process_at_) process_stream(false);
}

void Pipeline::stream_end() {
    if (!stopped() && !stream_done_) process_stream(true);
}

void Pipeline::process_stream(bool final) {
    const char *data = staging_.data();
    size_t      len  = staging_.size();
    if (!fmt_decided_) {
        fmt_ = resolve_format(data, data + len, final, &fmt_decided_);
        if (!fmt_decided_) {
            process_at_ = len + cfg_.runtime.chunk_bytes;
            return;
        }
    }
    size_t cut = 0; // bytes fully handed over
    std::shared_ptr<Buf> seg;
    auto make_segment = [&] {
        seg = std::make_shared<Buf>(std::move(staging_));
        data = seg->data();
    };

    if (fmt_ == InputFormat::Ndjson) {
        if (final) cut = len;
        else {
            const void *nl = nullptr;
            for (size_t i = len; i > 0; --i)
                if (data[i - 1] == '\n') {
                    nl = data + i - 1;
                    break;
                }
            cut = nl ? (size_t)((const char *)nl - data) + 1 : 0;
        }
        if (cut == 0) {
            process_at_ = len + cfg_.runtime.chunk_bytes;
            return;
        }
        make_segment();
        produce_ndjson(data, cut, stream_abs_, seg);
    } else {
        size_t start = 0;
        if (!nav_done_) {
            const char *body = nullptr;
            NavResult   nr   = navigate(cfg_.input.records, data, data + len, &body);
            if (nr == NavResult::Incomplete && !final) {
                process_at_ = len * 2;
                return;
            }
            if (nr == NavResult::Error || nr == NavResult::Incomplete) {
                if (simd::skip_ws(data, data + len) != data + len)
                    set_error(FBMDR_ERR_PARSE, nr == NavResult::Error ? "malformed JSON before the records array"
                                                                      : "unexpected end of input before the records array");
                stream_done_ = true;
                return;
            }
            if (nr == NavResult::NotFound) {
                FBMDR_LOG_WARN("input.records path '%s' not found in the input; no records", cfg_.input.records_text.c_str());
                stream_done_ = true;
                return;
            }
            whole_doc_ = nr == NavResult::Whole;
            nav_done_  = true;
            start      = (size_t)(body - data);
        }
        if (whole_doc_) {
            if (!final) {
                process_at_ = len * 2;
                return;
            }
            make_segment();
            const char *b = simd::skip_ws(data, data + len), *e = data + len;
            while (e > b && simd::is_ws(e[-1])) --e;
            std::vector<Span> spans{Span{b, (size_t)(e - b)}};
            if (e > b) produce_spans(spans, data, stream_abs_, seg, true);
            cut          = len;
            stream_done_ = true;
        } else {
            std::vector<Span> spans;
            ScanStatus        st;
            const char       *q = scanner_.scan(data + start, data + len,
                                                [&](const char *b, const char *e) { spans.push_back(Span{b, (size_t)(e - b)}); }, &st);
            if (st == ScanStatus::Error) {
                set_error(FBMDR_ERR_PARSE, "malformed JSON in the records array at byte " +
                                               std::to_string(stream_abs_ + (uint64_t)(q - data)));
                stream_done_ = true;
                return;
            }
            if (final && !scanner_.done()) {
                set_error(FBMDR_ERR_PARSE, "unexpected end of input inside the records array");
                stream_done_ = true;
                return;
            }
            cut = scanner_.done() ? len : (size_t)(q - data);
            if (scanner_.done()) stream_done_ = true;
            if (cut == 0 && spans.empty()) {
                process_at_ = len + cfg_.runtime.chunk_bytes;
                return;
            }
            make_segment();
            // Spans point into the old staging memory, now owned by seg.
            produce_spans(spans, data, stream_abs_, seg, true);
        }
    }
    // Keep the unconsumed tail for the next round.
    staging_ = Buf();
    if (cut < len) staging_.append(data + cut, len - cut);
    stream_abs_ += cut;
    process_at_ = std::max<size_t>(staging_.size() * 2, cfg_.runtime.chunk_bytes);
}

// ------------------------------------------------------------- finish

fbmdr_status Pipeline::finish(fbmdr_stats *stats, std::string *err) {
    // 1) every chunk parsed and handed to the reporter queues,
    // 2) reporter threads drain their queues and stop,
    // 3) reporters flush and close (releasing batches they retained),
    // 4) only then wait for every batch to be released.
    delivered_.wait();
    for (auto &r : reporters_) r->queue.close();
    for (auto &r : reporters_)
        if (r->thread.joinable()) r->thread.join();

    bool ok = !stopped();
    for (auto &r : reporters_) {
        ScopedPool sp(pool_.get());
        if (ok && !r->failed) {
            fbmdr_status st = r->vt->flush(r->state);
            if (st == FBMDR_OK) st = r->vt->close(r->state, &r->stats);
            if (st != FBMDR_OK) {
                std::string e = r->hctx.take_error();
                set_error(st, "reporter '" + r->spec->label + "' (" + r->spec->type + "): " + (e.empty() ? fbmdr_status_str(st) : e));
                ok = false;
            }
        } else if (!r->failed) {
            // Stopped early: still close so files are valid and resources freed.
            fbmdr_reporter_stats ignored{};
            r->vt->close(r->state, &ignored);
            r->stats = ignored;
        }
    }
    inflight_.wait();
    for (auto &r : reporters_) {
        r->vt->destroy(r->state);
        r->state = nullptr;
    }

    fbmdr_status st;
    {
        std::lock_guard<std::mutex> lock(err_mu_);
        st = status_;
        if (err) *err = error_;
    }
    if (st == FBMDR_OK && ext_cancel_ && ext_cancel_->load()) {
        st = FBMDR_ERR_CANCELLED;
        if (err) *err = "cancelled";
    }
    if (stats) {
        stats->bytes_in      = bytes_in_.load();
        stats->records_in    = records_in_.load();
        stats->rows_out      = rows_out_.load();
        stats->rows_rejected = rejected_.load();
        stats->batches       = nbatches_.load();
        stats->num_reporters = (uint32_t)std::min<size_t>(reporters_.size(), FBMDR_MAX_STATS_REPORTERS);
        for (uint32_t i = 0; i < stats->num_reporters; ++i) {
            std::memset(stats->reporters[i].type, 0, sizeof(stats->reporters[i].type));
            std::strncpy(stats->reporters[i].type, reporters_[i]->spec->label.c_str(), sizeof(stats->reporters[i].type) - 1);
            stats->reporters[i].stats = reporters_[i]->stats;
        }
    }
    return st;
}

} // namespace fbmdr
