// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

/*
 * fbmdr_reporter.h - the reporter ABI of fbmdr (fast bare metal data reporter).
 *
 * This header is the ONLY contract between the fbmdr core and a reporter.
 * Built-in reporters, reporters compiled into the repository, plugin
 * libraries (C, C++, C# NativeAOT, ...) and reporters registered at runtime
 * by a host application all use exactly this interface.
 *
 * A plugin does not need to link against the core: everything it needs is in
 * this header (plain structs and static inline helpers) or in the
 * fbmdr_host_api function table that the core hands over at load time.
 *
 * Pure C11. No C++ exceptions may cross this boundary.
 */
#ifndef FBMDR_REPORTER_H
#define FBMDR_REPORTER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- versions */

/* Bumped on any incompatible change. A core only loads reporters whose
 * abi_version equals its own. Compatible additions are appended to the end of
 * structs and detected with the struct_size fields. */
#define FBMDR_REPORTER_ABI_VERSION 1u

/* ---------------------------------------------------------------- exports */

#if defined(_WIN32)
#  define FBMDR_PLUGIN_EXPORT __declspec(dllexport)
#else
#  define FBMDR_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

/* ---------------------------------------------------------------- status */

typedef enum fbmdr_status {
    FBMDR_OK              = 0,
    FBMDR_ERR_INVALID_ARG = 1,  /* bad argument passed to an API call        */
    FBMDR_ERR_CONFIG      = 2,  /* configuration is invalid                  */
    FBMDR_ERR_IO          = 3,  /* file or network I/O failed                */
    FBMDR_ERR_PARSE       = 4,  /* input JSON is malformed                   */
    FBMDR_ERR_TYPE        = 5,  /* a value does not fit its declared type    */
    FBMDR_ERR_NO_MEMORY   = 6,
    FBMDR_ERR_NOT_FOUND   = 7,  /* unknown reporter, missing file, ...       */
    FBMDR_ERR_ABI         = 8,  /* plugin built for an incompatible ABI      */
    FBMDR_ERR_REPORTER    = 9,  /* a reporter failed                         */
    FBMDR_ERR_HTTP        = 10, /* HTTP request failed after all retries     */
    FBMDR_ERR_CANCELLED   = 11, /* fbmdr_cancel() was called                 */
    FBMDR_ERR_UNSUPPORTED = 12, /* feature not compiled in                   */
    FBMDR_ERR_INTERNAL    = 13,
    FBMDR_ERR_LICENSE_MISSING = 14, /* no fbmdr license was found           */
    FBMDR_ERR_LICENSE_INVALID = 15, /* the license is not valid for fbmdr   */
    FBMDR_ERR_LICENSE_EXPIRED = 16  /* the license expired (grace is over)  */
} fbmdr_status;

/* ---------------------------------------------------------------- types */

/* Column value types. The in-memory layout of each type is fixed:
 *   BOOL      uint8_t   (0 or 1)
 *   INT32     int32_t
 *   INT64     int64_t
 *   FLOAT32   float
 *   FLOAT64   double
 *   TIMESTAMP int64_t   microseconds since 1970-01-01T00:00:00Z
 *   STRING    fbmdr_str (UTF-8, not NUL terminated)
 *   JSON      fbmdr_str (raw JSON text of the value, e.g. an array)       */
typedef enum fbmdr_type {
    FBMDR_TYPE_BOOL      = 0,
    FBMDR_TYPE_INT32     = 1,
    FBMDR_TYPE_INT64     = 2,
    FBMDR_TYPE_FLOAT32   = 3,
    FBMDR_TYPE_FLOAT64   = 4,
    FBMDR_TYPE_TIMESTAMP = 5,
    FBMDR_TYPE_STRING    = 6,
    FBMDR_TYPE_JSON      = 7
} fbmdr_type;

/* A string view. Points into the input (zero copy) or into the batch arena.
 * Valid as long as the batch is alive. */
typedef struct fbmdr_str {
    const char *ptr;
    uint64_t    len;
} fbmdr_str;

/* One schema field (column). */
typedef struct fbmdr_field {
    const char *name; /* NUL terminated */
    fbmdr_type  type;
} fbmdr_field;

/* One column of a batch (columnar / struct-of-arrays layout).
 *   values   points to num_rows elements of the type's C layout
 *   validity bit i (LSB first) is 1 when row i is present; NULL = no nulls */
typedef struct fbmdr_column {
    const char    *name;
    fbmdr_type     type;
    const void    *values;
    const uint8_t *validity;
} fbmdr_column;

/* A batch of rows. Immutable while a reporter sees it. */
typedef struct fbmdr_batch {
    uint32_t            struct_size;  /* sizeof(fbmdr_batch) of the core     */
    uint32_t            num_columns;
    uint64_t            num_rows;
    uint64_t            index;        /* 0-based batch sequence number        */
    uint64_t            first_row;    /* global index of row 0 of this batch  */
    const fbmdr_column *columns;
    void               *internal;     /* core-owned, do not touch             */
} fbmdr_batch;

/* ------------------------------------------- inline batch helpers (no link) */

static inline int fbmdr_column_is_null(const fbmdr_column *c, uint64_t row) {
    return c->validity != NULL && ((c->validity[row >> 3] >> (row & 7)) & 1u) == 0;
}
static inline uint8_t fbmdr_column_bool(const fbmdr_column *c, uint64_t row) {
    return ((const uint8_t *)c->values)[row];
}
static inline int32_t fbmdr_column_int32(const fbmdr_column *c, uint64_t row) {
    return ((const int32_t *)c->values)[row];
}
static inline int64_t fbmdr_column_int64(const fbmdr_column *c, uint64_t row) {
    return ((const int64_t *)c->values)[row]; /* also TIMESTAMP */
}
static inline float fbmdr_column_float32(const fbmdr_column *c, uint64_t row) {
    return ((const float *)c->values)[row];
}
static inline double fbmdr_column_float64(const fbmdr_column *c, uint64_t row) {
    return ((const double *)c->values)[row];
}
static inline fbmdr_str fbmdr_column_str(const fbmdr_column *c, uint64_t row) {
    return ((const fbmdr_str *)c->values)[row]; /* STRING and JSON */
}

/* ---------------------------------------------------------------- host API */

typedef enum fbmdr_log_level {
    FBMDR_LOG_DEBUG = 0,
    FBMDR_LOG_INFO  = 1,
    FBMDR_LOG_WARN  = 2,
    FBMDR_LOG_ERROR = 3
} fbmdr_log_level;

/* Opaque handle to a reporter's options (its config object). */
typedef struct fbmdr_options fbmdr_options;

/* A heap buffer owned by the core. Release with host->buffer_free. */
typedef struct fbmdr_buffer {
    char    *data;
    uint64_t len;
    uint64_t cap;
} fbmdr_buffer;

typedef enum fbmdr_encoding {
    FBMDR_ENCODING_JSON_ARRAY = 0, /* [ {..}, {..} ]          */
    FBMDR_ENCODING_NDJSON     = 1, /* {..}\n{..}\n            */
    FBMDR_ENCODING_CSV        = 2  /* RFC 4180, no header     */
} fbmdr_encoding;

typedef struct fbmdr_http_header {
    const char *name;
    const char *value;
} fbmdr_http_header;

typedef struct fbmdr_http_request {
    uint32_t                 struct_size;
    const char              *method;      /* "POST", "PUT", ...          */
    const char              *url;
    const fbmdr_http_header *headers;
    size_t                   num_headers;
    const char              *body;
    uint64_t                 body_len;
    uint32_t                 timeout_ms;  /* 0 = 30000                   */
} fbmdr_http_request;

typedef struct fbmdr_http_response {
    long         status;  /* HTTP status code, 0 on transport failure */
    fbmdr_buffer body;
} fbmdr_http_response;

typedef void (*fbmdr_parallel_fn)(void *ctx, uint64_t begin, uint64_t end, uint32_t worker);

/* Function table the core gives to every reporter. All functions are
 * thread-safe unless noted. New functions are only ever appended. */
typedef struct fbmdr_host_api {
    uint32_t abi_version;
    uint32_t struct_size;

    /* Logging through the core's log callback. */
    void (*log)(fbmdr_log_level level, const char *msg);

    /* Attach an error message to the current reporter (host_ctx comes from
     * fbmdr_reporter_init). Call before returning a non-OK status. */
    void (*set_error)(void *host_ctx, const char *msg);

    /* Keep a batch alive past write_batch (needs FBMDR_CAP_RETAINS_BATCHES
     * semantics on the reporter side). Every retain needs one release. */
    void (*batch_retain)(const fbmdr_batch *batch);
    void (*batch_release)(const fbmdr_batch *batch);

    /* Option getters. key may be dotted ("retry.max"). Return 1 if found
     * and of the right kind, else 0 and *out is unchanged. Strings stay valid
     * for the lifetime of the reporter. */
    int (*opt_string)(const fbmdr_options *o, const char *key, const char **out);
    int (*opt_int)(const fbmdr_options *o, const char *key, int64_t *out);
    int (*opt_double)(const fbmdr_options *o, const char *key, double *out);
    int (*opt_bool)(const fbmdr_options *o, const char *key, int *out);

    /* Encode rows [row_begin, row_end) of a batch with the core's fast
     * encoders, appending to *out (start with a zeroed fbmdr_buffer). */
    fbmdr_status (*encode_batch)(const fbmdr_batch *batch, fbmdr_encoding enc,
                                 uint64_t row_begin, uint64_t row_end, fbmdr_buffer *out);
    void (*buffer_free)(fbmdr_buffer *buf);

    /* Blocking HTTP request (needs FBMDR_CURL). Free resp->body after use. */
    fbmdr_status (*http_request)(const fbmdr_http_request *req, fbmdr_http_response *resp);

    /* Run fn over [0, n) split into chunks on the core's thread pool and
     * wait for completion. worker is in [0, num_threads). */
    void (*parallel_for)(uint64_t n, fbmdr_parallel_fn fn, void *ctx);
} fbmdr_host_api;

/* ---------------------------------------------------------------- reporter */

/* What the core passes to a reporter's create(). */
typedef struct fbmdr_reporter_init {
    uint32_t               struct_size;
    const fbmdr_host_api  *host;
    void                  *host_ctx;          /* pass to host->set_error     */
    const char            *type;              /* the reporter type name      */
    const char            *options_json;      /* the reporter's config object */
    uint64_t               options_json_len;
    const fbmdr_options   *options;           /* use with host->opt_*        */
    uint32_t               num_fields;
    const fbmdr_field     *fields;            /* the schema                  */
    uint32_t               num_threads;       /* size of the core pool       */
    void                  *user_data;         /* copied from the vtable      */
} fbmdr_reporter_init;

typedef struct fbmdr_reporter_stats {
    uint64_t rows_written;
    uint64_t bytes_written;
    uint64_t requests;     /* HTTP style reporters */
    uint64_t failures;     /* rows / requests given up on */
} fbmdr_reporter_stats;

/* Capability flags. */
#define FBMDR_CAP_THREAD_SAFE     (1u << 0) /* write_batch may run concurrently */
#define FBMDR_CAP_RETAINS_BATCHES (1u << 1) /* uses batch_retain/release        */
#define FBMDR_CAP_UNORDERED       (1u << 2) /* batch order does not matter      */

/* The reporter interface. Every function except user_data must be set.
 * write_batch is called by one thread at a time per reporter instance unless
 * FBMDR_CAP_THREAD_SAFE is set. Batch memory is only valid during the call
 * unless retained. Order of calls: create, write_batch*, flush?, close,
 * destroy. destroy is called even if create or close failed (when state set). */
typedef struct fbmdr_reporter_vtable {
    uint32_t    abi_version;  /* = FBMDR_REPORTER_ABI_VERSION         */
    uint32_t    struct_size;  /* = sizeof(fbmdr_reporter_vtable)      */
    const char *name;         /* type name used in configs            */
    uint32_t    caps;
    void       *user_data;    /* handed back in fbmdr_reporter_init   */

    fbmdr_status (*create)(const fbmdr_reporter_init *init, void **state);
    fbmdr_status (*write_batch)(void *state, const fbmdr_batch *batch);
    fbmdr_status (*flush)(void *state);
    fbmdr_status (*close)(void *state, fbmdr_reporter_stats *stats);
    void         (*destroy)(void *state);
} fbmdr_reporter_vtable;

/* Symbol a plugin library exports. It returns an array of *count vtable
 * pointers that must stay valid until the library is unloaded. */
#define FBMDR_PLUGIN_INIT_SYMBOL "fbmdr_plugin_init"
typedef fbmdr_status (*fbmdr_plugin_init_fn)(const fbmdr_host_api *host,
                                             const fbmdr_reporter_vtable *const **out,
                                             size_t *count);

#ifdef __cplusplus
}
#endif

#endif /* FBMDR_REPORTER_H */
