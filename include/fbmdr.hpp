// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// fbmdr.hpp - header-only C++ SDK for writing fbmdr reporters.
//
// Write a class derived from fbmdr::Reporter and export it:
//
//   #include <fbmdr.hpp>
//
//   class CountReporter : public fbmdr::Reporter {
//   public:
//       void open(const fbmdr::Init &init) override { label_ = init.options().string("label", "rows"); }
//       void write(const fbmdr::BatchView &b) override { rows_ += b.rows(); }
//       void close(fbmdr_reporter_stats &st) override { st.rows_written = rows_; }
//   private:
//       std::string label_;
//       uint64_t    rows_ = 0;
//   };
//
//   FBMDR_EXPORT_REPORTERS(fbmdr::vtable_for<CountReporter>("count"))
//
// Build it as a shared library and reference it from a config:
//   { "type": "count", "plugin": "./libcount_reporter.dylib" }
//
// The plugin only needs these headers; it does not link the core. Exceptions
// thrown by the reporter are caught here and reported as errors.
#ifndef FBMDR_HPP
#define FBMDR_HPP

#include "fbmdr_reporter.h"

#include <cstring>
#include <exception>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fbmdr {

// Throw to fail with a specific status.
class ReporterError : public std::runtime_error {
public:
    explicit ReporterError(const std::string &msg, fbmdr_status st = FBMDR_ERR_REPORTER)
        : std::runtime_error(msg), status_(st) {}
    fbmdr_status status() const { return status_; }

private:
    fbmdr_status status_;
};

// ------------------------------------------------------------- options

class Options {
public:
    Options() = default;
    Options(const fbmdr_host_api *h, const fbmdr_options *o) : host_(h), opts_(o) {}

    bool has(const char *key) const {
        const char *s;
        int64_t     i;
        double      d;
        int         b;
        return host_ && (host_->opt_string(opts_, key, &s) || host_->opt_int(opts_, key, &i) ||
                         host_->opt_double(opts_, key, &d) || host_->opt_bool(opts_, key, &b));
    }
    std::string string(const char *key, const std::string &def = "") const {
        const char *s = nullptr;
        return host_ && host_->opt_string(opts_, key, &s) ? std::string(s) : def;
    }
    int64_t integer(const char *key, int64_t def = 0) const {
        int64_t v = def;
        if (host_) host_->opt_int(opts_, key, &v);
        return v;
    }
    double number(const char *key, double def = 0) const {
        double v = def;
        if (host_) host_->opt_double(opts_, key, &v);
        return v;
    }
    bool boolean(const char *key, bool def = false) const {
        int v = def;
        if (host_) host_->opt_bool(opts_, key, &v);
        return v != 0;
    }
    // Throws ReporterError if missing.
    std::string required_string(const char *key) const {
        const char *s = nullptr;
        if (!host_ || !host_->opt_string(opts_, key, &s))
            throw ReporterError(std::string("missing required option '") + key + "'", FBMDR_ERR_CONFIG);
        return s;
    }

private:
    const fbmdr_host_api *host_ = nullptr;
    const fbmdr_options  *opts_ = nullptr;
};

// ------------------------------------------------------------- batches

class ColumnView {
public:
    explicit ColumnView(const fbmdr_column *c) : c_(c) {}
    const char  *name() const { return c_->name; }
    fbmdr_type   type() const { return c_->type; }
    bool         has_nulls() const { return c_->validity != nullptr; }
    bool         is_null(uint64_t r) const { return fbmdr_column_is_null(c_, r) != 0; }
    bool         boolean(uint64_t r) const { return fbmdr_column_bool(c_, r) != 0; }
    int32_t      i32(uint64_t r) const { return fbmdr_column_int32(c_, r); }
    int64_t      i64(uint64_t r) const { return fbmdr_column_int64(c_, r); }
    int64_t      timestamp_us(uint64_t r) const { return fbmdr_column_int64(c_, r); }
    float        f32(uint64_t r) const { return fbmdr_column_float32(c_, r); }
    double       f64(uint64_t r) const { return fbmdr_column_float64(c_, r); }
    std::string_view str(uint64_t r) const {
        fbmdr_str s = fbmdr_column_str(c_, r);
        return std::string_view(s.ptr, (size_t)s.len);
    }
    // Any numeric type as double (0 for null / non-numeric).
    double as_double(uint64_t r) const {
        if (is_null(r)) return 0;
        switch (c_->type) {
        case FBMDR_TYPE_BOOL: return boolean(r);
        case FBMDR_TYPE_INT32: return i32(r);
        case FBMDR_TYPE_INT64:
        case FBMDR_TYPE_TIMESTAMP: return (double)i64(r);
        case FBMDR_TYPE_FLOAT32: return f32(r);
        case FBMDR_TYPE_FLOAT64: return f64(r);
        default: return 0;
        }
    }
    template <typename T> const T *data() const { return (const T *)c_->values; }
    const fbmdr_column *raw() const { return c_; }

private:
    const fbmdr_column *c_;
};

class BatchView {
public:
    explicit BatchView(const fbmdr_batch *b) : b_(b) {}
    uint64_t   rows() const { return b_->num_rows; }
    uint32_t   num_columns() const { return b_->num_columns; }
    uint64_t   index() const { return b_->index; }
    uint64_t   first_row() const { return b_->first_row; }
    ColumnView column(uint32_t i) const { return ColumnView(&b_->columns[i]); }
    // -1 when not found.
    int find(const char *name) const {
        for (uint32_t i = 0; i < b_->num_columns; ++i)
            if (std::strcmp(b_->columns[i].name, name) == 0) return (int)i;
        return -1;
    }
    const fbmdr_batch *raw() const { return b_; }

private:
    const fbmdr_batch *b_;
};

// ------------------------------------------------------------- init

class Init {
public:
    explicit Init(const fbmdr_reporter_init *i) : i_(i), opts_(i->host, i->options) {}
    const fbmdr_host_api *host() const { return i_->host; }
    const char           *type() const { return i_->type; }
    const Options        &options() const { return opts_; }
    std::string_view      options_json() const { return std::string_view(i_->options_json, (size_t)i_->options_json_len); }
    uint32_t              num_fields() const { return i_->num_fields; }
    const fbmdr_field    &field(uint32_t k) const { return i_->fields[k]; }
    uint32_t              num_threads() const { return i_->num_threads; }
    void                 *user_data() const { return i_->user_data; }
    const fbmdr_reporter_init *raw() const { return i_; }

private:
    const fbmdr_reporter_init *i_;
    Options                    opts_;
};

// ------------------------------------------------------------- reporter

class Reporter {
public:
    virtual ~Reporter() = default;
    virtual void open(const Init &init) {}
    virtual void write(const BatchView &batch) = 0;
    virtual void flush() {}
    virtual void close(fbmdr_reporter_stats &stats) {}

    // Helpers usable after open().
    const fbmdr_host_api *host() const { return host_; }
    void log(fbmdr_log_level level, const std::string &msg) const {
        if (host_) host_->log(level, msg.c_str());
    }
    // Encode rows with the core's fast encoders.
    std::string encode(const BatchView &b, fbmdr_encoding enc, uint64_t begin, uint64_t end) const {
        fbmdr_buffer buf = {nullptr, 0, 0};
        if (host_->encode_batch(b.raw(), enc, begin, end, &buf) != FBMDR_OK) throw ReporterError("encode failed");
        std::string s(buf.data ? buf.data : "", (size_t)buf.len);
        host_->buffer_free(&buf);
        return s;
    }

    // Internal: set by the adapter.
    const fbmdr_host_api *host_     = nullptr;
    void                 *host_ctx_ = nullptr;
};

namespace detail {

inline fbmdr_status report_exception(const fbmdr_host_api *h, void *ctx) {
    try {
        throw;
    } catch (const ReporterError &e) {
        if (h) h->set_error(ctx, e.what());
        return e.status();
    } catch (const std::bad_alloc &) {
        if (h) h->set_error(ctx, "out of memory");
        return FBMDR_ERR_NO_MEMORY;
    } catch (const std::exception &e) {
        if (h) h->set_error(ctx, e.what());
        return FBMDR_ERR_REPORTER;
    } catch (...) {
        if (h) h->set_error(ctx, "unknown C++ exception in reporter");
        return FBMDR_ERR_REPORTER;
    }
}

template <typename T> struct Adapter {
    static fbmdr_status create(const fbmdr_reporter_init *init, void **state) {
        T *r = nullptr;
        try {
            r            = new T();
            r->host_     = init->host;
            r->host_ctx_ = init->host_ctx;
            r->open(Init(init));
            *state = r;
            return FBMDR_OK;
        } catch (...) {
            fbmdr_status st = report_exception(init->host, init->host_ctx);
            delete r;
            *state = nullptr;
            return st;
        }
    }
    static fbmdr_status write_batch(void *state, const fbmdr_batch *b) {
        T *r = (T *)state;
        try {
            r->write(BatchView(b));
            return FBMDR_OK;
        } catch (...) {
            return report_exception(r->host_, r->host_ctx_);
        }
    }
    static fbmdr_status flush(void *state) {
        T *r = (T *)state;
        try {
            r->flush();
            return FBMDR_OK;
        } catch (...) {
            return report_exception(r->host_, r->host_ctx_);
        }
    }
    static fbmdr_status close(void *state, fbmdr_reporter_stats *st) {
        T *r = (T *)state;
        try {
            r->close(*st);
            return FBMDR_OK;
        } catch (...) {
            return report_exception(r->host_, r->host_ctx_);
        }
    }
    static void destroy(void *state) { delete (T *)state; }
};

} // namespace detail

// A static vtable for reporter class T. The returned pointer stays valid for
// the lifetime of the program / library. One vtable per (T, name) call site.
template <typename T> const fbmdr_reporter_vtable *vtable_for(const char *name, uint32_t caps = 0, void *user_data = nullptr) {
    static fbmdr_reporter_vtable vt = {
        FBMDR_REPORTER_ABI_VERSION, (uint32_t)sizeof(fbmdr_reporter_vtable), name, caps, user_data,
        &detail::Adapter<T>::create, &detail::Adapter<T>::write_batch, &detail::Adapter<T>::flush,
        &detail::Adapter<T>::close, &detail::Adapter<T>::destroy,
    };
    return &vt;
}

} // namespace fbmdr

// Export the plugin entry point listing one or more vtables:
//   FBMDR_EXPORT_REPORTERS(fbmdr::vtable_for<A>("a"), fbmdr::vtable_for<B>("b"))
#define FBMDR_EXPORT_REPORTERS(...)                                                                     \
    extern "C" FBMDR_PLUGIN_EXPORT fbmdr_status fbmdr_plugin_init(                                     \
        const fbmdr_host_api *host, const fbmdr_reporter_vtable *const **out, size_t *count) {         \
        if (!host || host->abi_version != FBMDR_REPORTER_ABI_VERSION) return FBMDR_ERR_ABI;            \
        static const fbmdr_reporter_vtable *const list[] = {__VA_ARGS__};                              \
        *out   = list;                                                                                  \
        *count = sizeof(list) / sizeof(list[0]);                                                        \
        return FBMDR_OK;                                                                                \
    }

#endif // FBMDR_HPP
