// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

/*
 * fbmdr.h - public C API of fbmdr (fast bare metal data reporter).
 *
 * Typical use:
 *
 *   fbmdr_ctx *ctx = NULL;
 *   if (fbmdr_ctx_create_from_config_file("report.json", &ctx) != FBMDR_OK) { ... }
 *   fbmdr_stats st;
 *   if (fbmdr_report_file(ctx, "input.ndjson", &st) != FBMDR_OK)
 *       fprintf(stderr, "%s\n", fbmdr_last_error(ctx));
 *   fbmdr_ctx_free(ctx);
 *
 * Pure C11. Every function returns a status; no exceptions cross the API.
 * A context may run one report at a time. Different contexts are independent.
 */
#ifndef FBMDR_H
#define FBMDR_H

#include "fbmdr_reporter.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  if defined(FBMDR_BUILD_SHARED)
#    define FBMDR_API __declspec(dllexport)
#  elif defined(FBMDR_USE_SHARED)
#    define FBMDR_API __declspec(dllimport)
#  else
#    define FBMDR_API
#  endif
#else
#  define FBMDR_API __attribute__((visibility("default")))
#endif

#define FBMDR_VERSION_MAJOR 4
#define FBMDR_VERSION_MINOR 0
#define FBMDR_VERSION_PATCH 0

typedef struct fbmdr_ctx    fbmdr_ctx;
typedef struct fbmdr_stream fbmdr_stream;

#define FBMDR_MAX_STATS_REPORTERS 16

typedef struct fbmdr_reporter_result {
    char                 type[48];
    fbmdr_reporter_stats stats;
} fbmdr_reporter_result;

typedef struct fbmdr_stats {
    uint64_t bytes_in;        /* input bytes consumed                      */
    uint64_t records_in;      /* records found in the input                */
    uint64_t rows_out;        /* rows handed to reporters                  */
    uint64_t rows_rejected;   /* rows dropped by on_row_error = "skip"     */
    uint64_t batches;
    uint64_t elapsed_ns;
    uint64_t peak_memory;     /* peak bytes held by batch arenas + buffers */
    uint32_t num_reporters;
    fbmdr_reporter_result reporters[FBMDR_MAX_STATS_REPORTERS];
} fbmdr_stats;

typedef void (*fbmdr_log_fn)(fbmdr_log_level level, const char *msg, void *user);

/* License states (fbmcp-l FBM1 licenses). */
typedef enum fbmdr_license_state {
    FBMDR_LICENSE_STATE_VALID               = 0,
    FBMDR_LICENSE_STATE_EXPIRING_SOON       = 1,
    FBMDR_LICENSE_STATE_GRACE_PERIOD        = 2,
    FBMDR_LICENSE_STATE_MISSING             = 3,
    FBMDR_LICENSE_STATE_INVALID_FORMAT      = 4,
    FBMDR_LICENSE_STATE_UNKNOWN_KEY         = 5,
    FBMDR_LICENSE_STATE_INVALID_SIGNATURE   = 6,
    FBMDR_LICENSE_STATE_WRONG_PRODUCT       = 7,
    FBMDR_LICENSE_STATE_UNSUPPORTED_VERSION = 8,
    FBMDR_LICENSE_STATE_REVOKED             = 9,
    FBMDR_LICENSE_STATE_CLOCK_SKEW          = 10,
    FBMDR_LICENSE_STATE_NOT_YET_VALID       = 11,
    FBMDR_LICENSE_STATE_EXPIRED             = 12
} fbmdr_license_state;

typedef struct fbmdr_license_info {
    uint32_t size;          /* set to sizeof(fbmdr_license_info) before the call */
    int32_t  state;         /* fbmdr_license_state                                */
    int32_t  usable;        /* non-zero when valid, expiring soon or in grace     */
    int32_t  in_grace;      /* non-zero during the grace period                   */
    int32_t  expiring_soon; /* non-zero within warn_days of the expiry            */
    int32_t  status;        /* FBMDR_OK or FBMDR_ERR_LICENSE_*                    */
    int32_t  max_major;
    int64_t  expires_at;    /* UTC epoch seconds; 0 = perpetual                   */
    int64_t  grace_ends_at; /* UTC epoch seconds; 0 = none/perpetual              */
    char     customer[128];
    char     license_id[64];
} fbmdr_license_info;

/* ------------------------------------------------------------- version */

FBMDR_API const char *fbmdr_version(void);
FBMDR_API const char *fbmdr_status_str(fbmdr_status st);
/* Comma separated list of compiled-in features, e.g. "neon,curl,sqlite". */
FBMDR_API const char *fbmdr_features(void);
FBMDR_API int fbmdr_attest(const uint8_t nonce[32], uint8_t out_mac[64]);

/* ------------------------------------------------------------- logging */

/* Process wide. NULL restores the default (stderr, warnings and up). */
FBMDR_API void fbmdr_set_log_callback(fbmdr_log_fn fn, void *user);
FBMDR_API void fbmdr_set_log_level(fbmdr_log_level min_level);

/* ------------------------------------------------------------- context */

/* Create a context from a JSON configuration (see README for the schema).
 * On failure *out is NULL and fbmdr_last_error(NULL) holds the message. */
FBMDR_API fbmdr_status fbmdr_ctx_create_from_config(const char *json, size_t len, fbmdr_ctx **out);
FBMDR_API fbmdr_status fbmdr_ctx_create_from_config_file(const char *path, fbmdr_ctx **out);
FBMDR_API void         fbmdr_ctx_free(fbmdr_ctx *ctx);

/* ------------------------------------------------------------- license */

/* Every report needs a usable fbmdr license (fbmcp-l, product "fbmdr"). A new
 * context finds it in FBMDR_LICENSE (the token), FBMDR_LICENSE_FILE, then
 * fbmdr.lic in the working directory, next to the library, next to the
 * program (macOS), %ProgramData%\fbm (Windows) or /etc/fbm. Without one,
 * reports return FBMDR_ERR_LICENSE_* and fbmdr_last_error() says why. */

/* Use this license instead: the token text, else the file at path (UTF-8).
 * Both NULL finds it again as at creation. Returns the license's status. */
FBMDR_API fbmdr_status fbmdr_ctx_set_license(fbmdr_ctx *ctx, const char *path, const char *text);
/* The license state of ctx. */
FBMDR_API fbmdr_status fbmdr_ctx_license_info(const fbmdr_ctx *ctx, fbmdr_license_info *out);
/* Verify a token offline with fbmdr's built-in keys (no context needed). */
FBMDR_API fbmdr_status fbmdr_verify_license(const char *token, fbmdr_license_info *out);

/* Last error message of ctx (or of the calling thread when ctx is NULL).
 * Valid until the next call on the same context. Never NULL. */
FBMDR_API const char *fbmdr_last_error(const fbmdr_ctx *ctx);

/* Ask a running report to stop. Thread-safe. The report returns
 * FBMDR_ERR_CANCELLED. */
FBMDR_API void fbmdr_cancel(fbmdr_ctx *ctx);

/* ------------------------------------------------------------- reporters */

/* Register a reporter implemented by the host application (C, C++, C# via
 * function pointers, ...). The vtable must stay valid while ctx lives.
 * Registration may happen after context creation: reporters named in the
 * config are resolved when a report starts. */
FBMDR_API fbmdr_status fbmdr_register_reporter(fbmdr_ctx *ctx, const fbmdr_reporter_vtable *vt);

/* Load a plugin library exporting fbmdr_plugin_init and register all of its
 * reporters with ctx. The library stays loaded until ctx is freed. */
FBMDR_API fbmdr_status fbmdr_load_plugin(fbmdr_ctx *ctx, const char *path);

/* Number of reporter types known to ctx and the name of the i-th one. */
FBMDR_API size_t      fbmdr_reporter_count(const fbmdr_ctx *ctx);
FBMDR_API const char *fbmdr_reporter_name(const fbmdr_ctx *ctx, size_t i);

/* ------------------------------------------------------------- reporting */

/* Report a whole file. The file is memory mapped; memory use is bounded by
 * runtime.memory_budget_mb, not by the file size. stats may be NULL. */
FBMDR_API fbmdr_status fbmdr_report_file(fbmdr_ctx *ctx, const char *path, fbmdr_stats *stats);

/* Report an in-memory buffer. The buffer must stay valid during the call. */
FBMDR_API fbmdr_status fbmdr_report_buffer(fbmdr_ctx *ctx, const void *data, size_t len, fbmdr_stats *stats);

/* Streaming: feed input in pieces of any size (records may be split across
 * calls). Data is copied, so the caller may reuse its buffer. */
FBMDR_API fbmdr_status fbmdr_stream_open(fbmdr_ctx *ctx, fbmdr_stream **out);
FBMDR_API fbmdr_status fbmdr_stream_feed(fbmdr_stream *s, const void *data, size_t len);
/* Finish the stream, wait for reporters, free s. stats may be NULL. */
FBMDR_API fbmdr_status fbmdr_stream_close(fbmdr_stream *s, fbmdr_stats *stats);

/* The host API table the core gives reporters. Handy for host-registered
 * reporters that want the core's encoders. */
FBMDR_API const fbmdr_host_api *fbmdr_host(void);

#ifdef __cplusplus
}
#endif

#endif /* FBMDR_H */
