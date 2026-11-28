// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "host_api.h"

#include "batch.h"
#include "core/log.h"
#include "core/threads.h"
#include "encode/encode.h"
#include "json/dom.h"

#include <cstdlib>

namespace fbmdr {

namespace {

thread_local ThreadPool *tl_pool = nullptr;

void h_log(fbmdr_log_level level, const char *msg) { log_msg(level, msg ? msg : ""); }

void h_set_error(void *ctx, const char *msg) {
    if (!ctx) return;
    auto                       *c = (ReporterHostCtx *)ctx;
    std::lock_guard<std::mutex> lock(c->mu);
    c->error = msg ? msg : "";
}

void h_retain(const fbmdr_batch *b) {
    if (b && b->internal) Batch::from_pub(b)->retain();
}
void h_release(const fbmdr_batch *b) {
    if (b && b->internal) Batch::from_pub(b)->release();
}

const Value *opt(const fbmdr_options *o, const char *key) {
    if (!o || !key) return nullptr;
    return ((const Value *)o)->find_path(key);
}

int h_opt_string(const fbmdr_options *o, const char *key, const char **out) {
    const Value *v = opt(o, key);
    if (!v || !v->is_string()) return 0;
    *out = v->as_string().c_str();
    return 1;
}
int h_opt_int(const fbmdr_options *o, const char *key, int64_t *out) {
    const Value *v = opt(o, key);
    if (!v || !v->is_number()) return 0;
    *out = v->as_int();
    return 1;
}
int h_opt_double(const fbmdr_options *o, const char *key, double *out) {
    const Value *v = opt(o, key);
    if (!v || !v->is_number()) return 0;
    *out = v->as_double();
    return 1;
}
int h_opt_bool(const fbmdr_options *o, const char *key, int *out) {
    const Value *v = opt(o, key);
    if (!v || !v->is_bool()) return 0;
    *out = v->as_bool() ? 1 : 0;
    return 1;
}

fbmdr_status h_encode(const fbmdr_batch *b, fbmdr_encoding enc, uint64_t begin, uint64_t end, fbmdr_buffer *out) {
    if (!b || !out || begin > end || end > b->num_rows) return FBMDR_ERR_INVALID_ARG;
    try {
        Buf buf;
        buf.adopt(out);
        RowSel sel;
        sel.begin = begin, sel.end = end;
        switch (enc) {
        case FBMDR_ENCODING_JSON_ARRAY: {
            JsonEncoder je(b);
            buf.push('[');
            je.encode_rows(b, sel, ",", buf);
            buf.push(']');
            break;
        }
        case FBMDR_ENCODING_NDJSON: {
            JsonEncoder je(b);
            je.encode_rows(b, sel, "\n", buf);
            if (end > begin) buf.push('\n');
            break;
        }
        case FBMDR_ENCODING_CSV: {
            CsvOptions o;
            csv_encode_rows(b, sel, o, buf);
            break;
        }
        default: buf.move_to(out); return FBMDR_ERR_INVALID_ARG;
        }
        buf.move_to(out);
        return FBMDR_OK;
    } catch (...) {
        return FBMDR_ERR_NO_MEMORY;
    }
}

void h_buffer_free(fbmdr_buffer *b) {
    if (!b) return;
    Buf tmp;
    tmp.adopt(b); // frees on scope exit with correct accounting
}

fbmdr_status h_http(const fbmdr_http_request *req, fbmdr_http_response *resp) {
    try {
        return http_request_blocking(req, resp);
    } catch (...) {
        return FBMDR_ERR_HTTP;
    }
}

void h_parallel_for(uint64_t n, fbmdr_parallel_fn fn, void *ctx) {
    if (!fn) return;
    ThreadPool *pool = tl_pool;
    if (!pool) {
        fn(ctx, 0, n, 0);
        return;
    }
    pool->parallel_for(n, 1, [&](uint64_t b, uint64_t e, unsigned w) { fn(ctx, b, e, w); });
}

const fbmdr_host_api kHost = {
    FBMDR_REPORTER_ABI_VERSION,
    (uint32_t)sizeof(fbmdr_host_api),
    &h_log,
    &h_set_error,
    &h_retain,
    &h_release,
    &h_opt_string,
    &h_opt_int,
    &h_opt_double,
    &h_opt_bool,
    &h_encode,
    &h_buffer_free,
    &h_http,
    &h_parallel_for,
};

} // namespace

const fbmdr_host_api *host_api() { return &kHost; }

ScopedPool::ScopedPool(ThreadPool *p) : prev_(tl_pool) { tl_pool = p; }
ScopedPool::~ScopedPool() { tl_pool = prev_; }

} // namespace fbmdr
