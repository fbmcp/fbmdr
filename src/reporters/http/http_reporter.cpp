// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// HTTP reporter: sends rows to any HTTP API.
//
// Everything about the request is configurable, so one reporter fits most
// APIs: method, URL and header templates, query parameters, auth, body format
// or a free body template, batching limits, gzip, concurrency, rate limit,
// retries and what counts as success.
//
// Options (see README for the full reference):
//   url            URL template (required), e.g. "https://api.x.com/v1/{{tenant|url}}/events"
//   method         default "POST"
//   headers        object: name -> template
//   query          object: name -> template (url-encoded and appended)
//   auth           {"type":"bearer","token":".."} | {"type":"basic","username":"..","password":".."}
//                  | {"type":"api_key","name":"X-Api-Key","value":"..","in":"header|query"}
//   body.mode      "batch" (default: many rows per request) or "per_row"
//   body.format    "json_array" (default), "ndjson", "csv", "json" (one object, per_row),
//                  "form" (per_row), "template", "none"
//   body.template  body text with {{rows}}, {{row_count}}, {{field}}, ... (format "template")
//   body.wrap_rows_as  shortcut for template {"<name>": {{rows}}}
//   body.csv_header    include a header line in csv bodies, default true
//   batch.max_rows     rows per request, default 10000
//   batch.max_bytes    body bytes per request, default 16 MiB
//   compression        "none" (default) or "gzip"
//   compression_level  gzip deflate level 1-9, default 1 (fastest)
//   concurrency        requests in flight, default 4
//   rate_limit.requests_per_sec   default unlimited
//   retry.max / retry.backoff_ms / retry.max_backoff_ms / retry.on_status
//   success_status list of codes, default any 2xx
//   timeout_ms     per request, default 30000
//   on_failure     "fail" (default), "skip" or "dead_letter"
//   dead_letter_path  file for failed request bodies (one JSON line each)
//   verify_tls, ca_file, proxy, http2
#include "reporters/builtin.h"

#include "encode/template.h"
#include "encode/zip_writer.h"
#include "http_client.h"
#include "json/dom.h"

#include <map>
#include <mutex>

namespace fbmdr {

namespace {

enum class BodyFormat { JsonArray, Ndjson, Csv, JsonObject, Form, Template, None };

void gzip_buf(const char *data, size_t len, Deflater &d, Buf &out) {
    out.clear();
    out.reserve(std::max<size_t>(len / 4 + 64, 128));
    const unsigned char hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
    out.append(hdr, 10);
    d.compress(data ? data : "", len, true, out);
    uint32_t      crc = len ? crc32_update(0, data, len) : 0;
    uint32_t      isz = (uint32_t)len;
    unsigned char tail[8];
    for (int i = 0; i < 4; ++i) tail[i] = (unsigned char)((crc >> (8 * i)) & 0xff);
    for (int i = 0; i < 4; ++i) tail[4 + i] = (unsigned char)((isz >> (8 * i)) & 0xff);
    out.append(tail, 8);
}

// Thread-safe pool of reusable Deflater instances (~330 KiB each).
class DeflaterPool {
public:
    void set_level(int level) { level_ = level; }

    struct Lease {
        DeflaterPool             *pool = nullptr;
        std::unique_ptr<Deflater> d;
        Lease(DeflaterPool *p, std::unique_ptr<Deflater> def) : pool(p), d(std::move(def)) {}
        ~Lease() {
            if (pool && d) pool->release(std::move(d));
        }
        Lease(const Lease &)            = delete;
        Lease &operator=(const Lease &) = delete;
        Deflater &operator*() { return *d; }
    };

    Lease acquire() {
        std::unique_ptr<Deflater> d;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!free_.empty()) {
                d = std::move(free_.back());
                free_.pop_back();
            }
        }
        if (!d) d = std::make_unique<Deflater>(level_);
        return Lease(this, std::move(d));
    }

private:
    void release(std::unique_ptr<Deflater> d) {
        std::lock_guard<std::mutex> lock(mu_);
        free_.push_back(std::move(d));
    }

    int                                    level_ = 1;
    std::mutex                             mu_;
    std::vector<std::unique_ptr<Deflater>> free_;
};

} // namespace

class HttpReporter : public Reporter {
public:
    ~HttpReporter() override {
        try {
            engine_.reset();
        } catch (...) {
        }
    }

    void open(const Init &init) override {
        const Options &o    = init.options();
        const Value   *opts = (const Value *)init.raw()->options;
        fields_.assign(init.raw()->fields, init.raw()->fields + init.num_fields());
        const fbmdr_field *F  = fields_.data();
        const uint32_t     NF = (uint32_t)fields_.size();

        method_ = o.string("method", "POST");
        // URL + query parameters.
        std::string url = o.required_string("url");
        std::string query;
        if (const Value *q = opts->get("query")) {
            if (!q->is_object()) throw ReporterError("query must be an object", FBMDR_ERR_CONFIG);
            for (const auto &m : q->members()) {
                Buf k;
                append_url_encoded(k, m.first.data(), m.first.size());
                std::string v = m.second.is_string() ? m.second.as_string() : m.second.dump();
                // Values are templates; constant text is url-encoded here.
                if (v.find("{{") == std::string::npos) {
                    Buf ev;
                    append_url_encoded(ev, v.data(), v.size());
                    v.assign(ev.data() ? ev.data() : "", ev.size());
                }
                query += (query.empty() ? "" : "&") + std::string(k.data(), k.size()) + "=" + v;
            }
        }
        // Auth.
        std::vector<std::pair<std::string, std::string>> headers;
        if (const Value *a = opts->get("auth")) {
            std::string type = a->get_string("type");
            if (type == "bearer") {
                headers.emplace_back("Authorization", "Bearer " + a->get_string("token"));
            } else if (type == "basic") {
                headers.emplace_back("Authorization", "Basic " + base64(a->get_string("username") + ":" + a->get_string("password")));
            } else if (type == "api_key") {
                std::string name = a->get_string("name", "X-API-Key"), value = a->get_string("value");
                if (a->get_string("in", "header") == "query") {
                    Buf ev;
                    append_url_encoded(ev, value.data(), value.size());
                    query += (query.empty() ? "" : "&") + name + "=" + std::string(ev.data() ? ev.data() : "", ev.size());
                } else {
                    headers.emplace_back(name, value);
                }
            } else if (!type.empty() && type != "none") {
                throw ReporterError("auth.type must be bearer, basic, api_key or none", FBMDR_ERR_CONFIG);
            }
        }
        if (!query.empty()) url += (url.find('?') == std::string::npos ? "?" : "&") + query;
        url_tpl_ = Template::compile(url, F, NF, TplEscape::Url);

        // Body.
        const Value *body = opts->get("body");
        std::string  mode = body ? body->get_string("mode", "batch") : "batch";
        if (mode != "batch" && mode != "per_row") throw ReporterError("body.mode must be batch or per_row", FBMDR_ERR_CONFIG);
        per_row_ = mode == "per_row";
        std::string fmt = body ? body->get_string("format", "") : "";
        std::string tpl = body ? body->get_string("template", "") : "";
        std::string wrap = body ? body->get_string("wrap_rows_as", "") : "";
        if (!wrap.empty()) {
            std::string k;
            json_quote(k, wrap.data(), wrap.size());
            tpl = "{" + k + ":{{rows}}}";
            if (fmt.empty()) fmt = "template";
        }
        if (fmt.empty()) fmt = !tpl.empty() ? "template" : per_row_ ? "json" : "json_array";
        if (fmt == "json_array") format_ = BodyFormat::JsonArray;
        else if (fmt == "ndjson") format_ = BodyFormat::Ndjson;
        else if (fmt == "csv") format_ = BodyFormat::Csv;
        else if (fmt == "json") format_ = BodyFormat::JsonObject;
        else if (fmt == "form") format_ = BodyFormat::Form;
        else if (fmt == "template") format_ = BodyFormat::Template;
        else if (fmt == "none") format_ = BodyFormat::None;
        else throw ReporterError("unknown body.format '" + fmt + "'", FBMDR_ERR_CONFIG);
        if ((format_ == BodyFormat::JsonObject || format_ == BodyFormat::Form) && !per_row_)
            throw ReporterError("body.format '" + fmt + "' needs body.mode per_row", FBMDR_ERR_CONFIG);
        if (format_ == BodyFormat::Template) {
            if (tpl.empty()) throw ReporterError("body.template is required for format template", FBMDR_ERR_CONFIG);
            body_tpl_ = Template::compile(tpl, F, NF, TplEscape::Json);
            if (!per_row_ && body_tpl_.uses_row_fields())
                throw ReporterError("body.template uses row fields; use body.mode per_row or {{rows}}", FBMDR_ERR_CONFIG);
        }
        csv_header_ = body ? body->get_bool("csv_header", true) : true;

        const char *ctype = "application/json";
        if (format_ == BodyFormat::Ndjson) ctype = "application/x-ndjson";
        else if (format_ == BodyFormat::Csv) ctype = "text/csv";
        else if (format_ == BodyFormat::Form) ctype = "application/x-www-form-urlencoded";
        bool has_ctype = false;
        if (const Value *h = opts->get("headers")) {
            if (!h->is_object()) throw ReporterError("headers must be an object", FBMDR_ERR_CONFIG);
            for (const auto &m : h->members()) {
                std::string v = m.second.is_string() ? m.second.as_string() : m.second.dump();
                headers.emplace_back(m.first, v);
            }
        }
        for (const auto &h : headers) {
            std::string lower;
            for (char c : h.first) lower += (char)std::tolower((unsigned char)c);
            if (lower == "content-type") has_ctype = true;
            header_tpls_.emplace_back(h.first, Template::compile(h.second, F, NF, TplEscape::Raw));
        }
        if (!has_ctype && format_ != BodyFormat::None) header_tpls_.emplace_back("Content-Type", Template::compile(ctype, F, NF, TplEscape::Raw));
        gzip_              = o.string("compression", "none") == "gzip";
        compression_level_ = (int)o.integer("compression_level", 1);
        if (compression_level_ < 1 || compression_level_ > 9)
            throw ReporterError("compression_level must be 1..9", FBMDR_ERR_CONFIG);
        deflaters_.set_level(compression_level_);
        if (gzip_) header_tpls_.emplace_back("Content-Encoding", Template::compile("gzip", F, NF, TplEscape::Raw));
        tpl_uses_req_idx_ = (format_ == BodyFormat::Template) && (body_tpl_.source().find("request_index") != std::string::npos);
        tpl_inline_       = false;
        if (format_ == BodyFormat::Template && !per_row_) {
            const std::string &src = body_tpl_.source();
            size_t             pos = src.find("{{rows}}");
            if (pos != std::string::npos) {
                std::string pre = src.substr(0, pos);
                std::string suf = src.substr(pos + 8);
                // Safe to pre-render prefix before rows are encoded only when it
                // depends on nothing that changes while rows accumulate
                // (literals and request_index are invariant until flush_pending).
                if (pre.find("row_count") == std::string::npos &&
                    pre.find("batch_index") == std::string::npos &&
                    pre.find("now") == std::string::npos) {
                    Template tp = Template::compile(pre, F, NF, TplEscape::Json);
                    Template ts = Template::compile(suf, F, NF, TplEscape::Json);
                    if (!tp.uses_rows() && !ts.uses_rows() && !tp.uses_row_fields() && !ts.uses_row_fields()) {
                        tpl_prefix_ = std::move(tp);
                        tpl_suffix_ = std::move(ts);
                        tpl_inline_ = true;
                    }
                }
            }
        }
        row_dependent_ = url_tpl_.uses_row_fields();
        for (const auto &h : header_tpls_) row_dependent_ = row_dependent_ || h.second.uses_row_fields();

        max_rows_  = (uint64_t)std::max<int64_t>(1, o.integer("batch.max_rows", 10000));
        max_bytes_ = (uint64_t)std::max<int64_t>(1024, o.integer("batch.max_bytes", 16 << 20));
        timeout_   = (uint32_t)o.integer("timeout_ms", 60000);

        HttpPolicy pol;
        pol.concurrency      = (int)o.integer("concurrency", 4);
        concurrency_         = std::max(1, pol.concurrency);
        pol.max_retries      = (int)o.integer("retry.max", 3);
        pol.backoff_ms       = (uint32_t)o.integer("retry.backoff_ms", 200);
        pol.max_backoff_ms   = (uint32_t)o.integer("retry.max_backoff_ms", 30000);
        pol.requests_per_sec = o.number("rate_limit.requests_per_sec", 0);
        pol.http2            = o.boolean("http2", true);
        pol.verify_tls       = o.boolean("verify_tls", true);
        pol.ca_file          = o.string("ca_file", "");
        pol.proxy            = o.string("proxy", "");
        if (const Value *rs = opts->find_path("retry.on_status")) {
            pol.retry_status.clear();
            for (const Value &v : rs->items()) pol.retry_status.push_back((long)v.as_int());
        }
        if (const Value *ss = opts->get("success_status")) {
            for (const Value &v : ss->items()) pol.success_status.push_back((long)v.as_int());
        }
        std::string onf = o.string("on_failure", "fail");
        if (onf == "fail") on_failure_ = 0;
        else if (onf == "skip") on_failure_ = 1;
        else if (onf == "dead_letter") on_failure_ = 2;
        else throw ReporterError("on_failure must be fail, skip or dead_letter", FBMDR_ERR_CONFIG);
        if (on_failure_ == 2) dead_letter_.open(o.required_string("dead_letter_path"), true);

        engine_ = std::make_unique<HttpEngine>(pol, [this](const HttpRequest &r, const HttpResult &res, bool ok) {
            on_done(r, res, ok);
        });
    }

    void write(const BatchView &bv) override {
        check_failed();
        const fbmdr_batch *b = bv.raw();
        if (json_.keys.empty()) json_.init(b->columns, b->num_columns);
        batch_index_ = bv.index();
        const uint64_t n = bv.rows();
        if (n == 0) return;
        if (per_row_) {
            for (uint64_t r = 0; r < n; ++r) send_row(b, r);
        } else if (!row_dependent_) {
            if (format_ == BodyFormat::None) {
                std::vector<ChunkSpec> chunks;
                for (uint64_t off = 0; off < n; off += max_rows_)
                    chunks.push_back({nullptr, off, std::min<uint64_t>(max_rows_, n - off), 0});
                send_chunks(b, chunks);
            } else if (pending_rows_ == 0 && n >= max_rows_) {
                uint64_t               full = (n / max_rows_) * max_rows_;
                std::vector<ChunkSpec> chunks;
                for (uint64_t off = 0; off < full; off += max_rows_)
                    chunks.push_back({nullptr, off, max_rows_, 0});
                send_chunks(b, chunks);
                if (full < n) append_coalesced(b, full, n - full);
            } else {
                append_coalesced(b, 0, n);
            }
        } else {
            // Group rows by their rendered URL + headers, keeping first-seen order.
            std::map<std::string, size_t>      index;
            std::vector<std::vector<uint32_t>> groups;
            for (uint64_t r = 0; r < n; ++r) {
                std::string key = request_key(b, r);
                auto        it  = index.find(key);
                if (it == index.end()) {
                    index.emplace(key, groups.size());
                    groups.emplace_back();
                    groups.back().push_back((uint32_t)r);
                } else {
                    groups[it->second].push_back((uint32_t)r);
                }
            }
            std::vector<ChunkSpec> chunks;
            for (const auto &g : groups) {
                for (size_t off = 0; off < g.size(); off += (size_t)max_rows_)
                    chunks.push_back({g.data() + off, 0, std::min<uint64_t>(max_rows_, (uint64_t)(g.size() - off)), g[0]});
            }
            send_chunks(b, chunks);
        }
        check_failed();
    }

    void flush() override {
        flush_pending();
        engine_->drain();
        check_failed();
    }

    void close(fbmdr_reporter_stats &st) override {
        flush_pending();
        engine_->drain();
        coalesce_slices_.clear();
        pending_raw_.release();
        std::lock_guard<std::mutex> lock(mu_);
        st = stats_;
        dead_letter_.close();
        if (failed_ && on_failure_ == 0) throw ReporterError(fail_msg_, FBMDR_ERR_HTTP);
    }

private:
    struct ChunkSpec {
        const uint32_t *idx     = nullptr; // nullptr => contiguous [begin, begin + count)
        uint64_t        begin   = 0;
        uint64_t        count   = 0;
        uint64_t        key_row = 0;
    };

    struct PreparedBody {
        Buf      body;
        uint64_t nrows    = 0;
        bool     rendered = false; // true when template + gzip already applied
    };

    static std::string base64(const std::string &in) {
        static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string       out;
        size_t            i = 0;
        for (; i + 2 < in.size(); i += 3) {
            uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8) | (uint8_t)in[i + 2];
            out += t[v >> 18], out += t[(v >> 12) & 63], out += t[(v >> 6) & 63], out += t[v & 63];
        }
        if (i + 1 == in.size()) {
            uint32_t v = (uint8_t)in[i] << 16;
            out += t[v >> 18], out += t[(v >> 12) & 63], out += "==";
        } else if (i + 2 == in.size()) {
            uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8);
            out += t[v >> 18], out += t[(v >> 12) & 63], out += t[(v >> 6) & 63], out += '=';
        }
        return out;
    }

    void check_failed() {
        std::lock_guard<std::mutex> lock(mu_);
        if (failed_ && on_failure_ == 0) throw ReporterError(fail_msg_, FBMDR_ERR_HTTP);
    }

    TplContext ctx_for(const fbmdr_batch *b, uint64_t row) const {
        TplContext c;
        c.batch         = b;
        c.row           = row;
        c.batch_index   = batch_index_;
        c.request_index = request_index_;
        return c;
    }

    std::string request_key(const fbmdr_batch *b, uint64_t row) const {
        TplContext  c = ctx_for(b, row);
        std::string k = url_tpl_.render_string(c);
        for (const auto &h : header_tpls_)
            if (h.second.uses_row_fields()) k += "\n" + h.second.render_string(c);
        return k;
    }

    // Encode one row in the body format (batch mode). Thread-safe.
    void encode_row(const fbmdr_batch *b, uint64_t r, Buf &out, bool first) const {
        switch (format_) {
        case BodyFormat::JsonArray:
        case BodyFormat::Template:
            if (!first) out.push(',');
            json_.encode_row(b, r, out);
            break;
        case BodyFormat::Ndjson:
            json_.encode_row(b, r, out);
            out.push('\n');
            break;
        case BodyFormat::Csv: {
            RowSel sel;
            sel.begin = r, sel.end = r + 1;
            csv_encode_rows(b, sel, csv_, out);
            break;
        }
        default: break;
        }
    }

    // Compress a large buffer across parallel deflate slices (pigz style: each
    // slice except the last ends with a sync flush, and CRCs are combined).
    void gzip_buf_parallel(const char *data, size_t len, Buf &out) {
        if (len < (256u << 10)) {
            auto d = deflaters_.acquire();
            gzip_buf(data, len, *d, out);
            return;
        }
        const size_t parts = std::min<size_t>(len / (128u << 10), 16);
        struct Slice {
            Buf      z;
            uint32_t crc = 0;
            size_t   raw = 0;
        };
        std::vector<Slice> slices(parts);
        struct Ctx {
            DeflaterPool       *pool;
            const char         *data;
            size_t              len;
            size_t              parts;
            std::vector<Slice> *slices;
        } ctx{&deflaters_, data, len, parts, &slices};
        host()->parallel_for(
            parts,
            [](void *p, uint64_t lo, uint64_t hi, uint32_t) {
                Ctx *c = (Ctx *)p;
                auto d = c->pool->acquire();
                for (uint64_t i = lo; i < hi; ++i) {
                    size_t sb = (size_t)((uint64_t)c->len * i / c->parts);
                    size_t se = (size_t)((uint64_t)c->len * (i + 1) / c->parts);
                    Slice &s  = (*c->slices)[(size_t)i];
                    s.raw     = se - sb;
                    s.z.reserve(s.raw / 4 + 64);
                    bool finish = (i + 1 == c->parts);
                    (*d).compress(c->data + sb, s.raw, finish, s.z);
                    s.crc = crc32_update(0, c->data + sb, s.raw);
                }
            },
            &ctx);
        size_t total = 10 + 8;
        for (const auto &s : slices) total += s.z.size();
        out.clear();
        out.reserve(total);
        const unsigned char hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
        out.append(hdr, 10);
        uint32_t crc = 0;
        for (size_t i = 0; i < parts; ++i) {
            if (slices[i].z.size()) out.append(slices[i].z.data(), slices[i].z.size());
            crc = (i == 0) ? slices[i].crc : crc32_combine(crc, slices[i].crc, slices[i].raw);
        }
        uint32_t      isz = (uint32_t)len;
        unsigned char tail[8];
        for (int i = 0; i < 4; ++i) tail[i] = (unsigned char)((crc >> (8 * i)) & 0xff);
        for (int i = 0; i < 4; ++i) tail[4 + i] = (unsigned char)((isz >> (8 * i)) & 0xff);
        out.append(tail, 8);
    }

    // Finalize a raw body (apply template if not request_index-dependent, and gzip). Thread-safe.
    void finalize_raw_body(const fbmdr_batch *b, uint64_t key_row, Buf &raw, uint64_t nrows,
                           PreparedBody &out, bool parallel_gzip) {
        out.nrows = nrows;
        if (format_ == BodyFormat::Template && tpl_uses_req_idx_) {
            // Defer template rendering + gzip to submit_prepared where request_index_ is exact.
            out.body     = std::move(raw);
            out.rendered = false;
            return;
        }
        if (format_ == BodyFormat::Template) {
            TplContext c;
            c.batch       = b;
            c.row         = key_row;
            c.batch_index = batch_index_;
            c.row_count   = nrows;
            c.rows        = raw.data() ? raw.data() : "";
            c.rows_len    = raw.size();
            Buf rendered;
            rendered.reserve(raw.size() + 64);
            body_tpl_.render(rendered, c);
            raw = std::move(rendered);
        }
        if (gzip_) {
            if (parallel_gzip) {
                gzip_buf_parallel(raw.data(), raw.size(), out.body);
            } else {
                auto d = deflaters_.acquire();
                gzip_buf(raw.data(), raw.size(), *d, out.body);
            }
        } else {
            out.body = std::move(raw);
        }
        out.rendered = true;
    }

    // Encode one chunk (at most max_rows_ rows), splitting further on max_bytes_. Thread-safe.
    void encode_chunk(const fbmdr_batch *b, const ChunkSpec &ch, std::vector<PreparedBody> &out,
                      bool parallel_gzip) {
        if (format_ == BodyFormat::None) {
            PreparedBody pb;
            pb.nrows    = ch.count;
            pb.rendered = true;
            if (gzip_) {
                auto d = deflaters_.acquire();
                gzip_buf("", 0, *d, pb.body);
            }
            out.push_back(std::move(pb));
            return;
        }
        const bool is_arr = (format_ == BodyFormat::JsonArray || format_ == BodyFormat::Template);
        uint64_t   i      = 0;
        while (i < ch.count) {
            Buf raw;
            raw.reserve((size_t)std::min<uint64_t>((ch.count - i) * 128 + 64, max_bytes_));
            if (is_arr) raw.push('[');
            else if (format_ == BodyFormat::Csv && csv_header_)
                csv_encode_header(fields_.data(), (uint32_t)fields_.size(), csv_, raw);
            uint64_t start = i;
            bool     first = true;
            while (i < ch.count) {
                size_t   before = raw.size();
                uint64_t row    = ch.idx ? (uint64_t)ch.idx[i] : (ch.begin + i);
                encode_row(b, row, raw, first);
                size_t check_sz = raw.size() + (is_arr ? 1 : 0);
                if (check_sz > max_bytes_ && i > start) { // row does not fit: next request
                    raw.resize(before);
                    break;
                }
                first = false;
                ++i;
            }
            if (is_arr) raw.push(']');
            PreparedBody pb;
            finalize_raw_body(b, ch.key_row, raw, i - start, pb, parallel_gzip);
            out.push_back(std::move(pb));
        }
    }

    // Single chunk with many rows: parallelize row encoding across slices, then assemble/compress.
    void send_single_large_chunk(const fbmdr_batch *b, const ChunkSpec &ch) {
        const size_t parts  = std::min<size_t>((size_t)((ch.count + 127) / 128), 64);
        const bool   is_arr = (format_ == BodyFormat::JsonArray || format_ == BodyFormat::Template);
        std::vector<Buf> slices(parts);
        struct Ctx {
            const HttpReporter *self;
            const fbmdr_batch  *b;
            ChunkSpec           ch;
            size_t              parts;
            bool                is_arr;
            std::vector<Buf>   *slices;
        } ctx{this, b, ch, parts, is_arr, &slices};
        host()->parallel_for(
            parts,
            [](void *p, uint64_t lo, uint64_t hi, uint32_t) {
                Ctx *c = (Ctx *)p;
                for (uint64_t i = lo; i < hi; ++i) {
                    uint64_t rb  = c->ch.count * i / c->parts;
                    uint64_t re  = c->ch.count * (i + 1) / c->parts;
                    Buf     &out = (*c->slices)[i];
                    out.reserve((size_t)((re - rb) * 128));
                    RowSel sel;
                    if (c->ch.idx) {
                        sel.idx   = c->ch.idx;
                        sel.begin = rb;
                        sel.end   = re;
                    } else {
                        sel.begin = c->ch.begin + rb;
                        sel.end   = c->ch.begin + re;
                    }
                    if (c->is_arr) {
                        if (i > 0 && rb < re) out.push(',');
                        c->self->json_.encode_rows(c->b, sel, ",", out);
                    } else if (c->self->format_ == BodyFormat::Ndjson) {
                        if (rb < re) {
                            c->self->json_.encode_rows(c->b, sel, "\n", out);
                            out.push('\n');
                        }
                    } else if (c->self->format_ == BodyFormat::Csv) {
                        csv_encode_rows(c->b, sel, c->self->csv_, out);
                    }
                }
            },
            &ctx);

        Buf hdr;
        if (format_ == BodyFormat::Csv && csv_header_)
            csv_encode_header(fields_.data(), (uint32_t)fields_.size(), csv_, hdr);
        size_t total = hdr.size() + (is_arr ? 2 : 0);
        for (const auto &s : slices) total += s.size();

        if (total <= max_bytes_) {
            Buf raw;
            if (tpl_inline_) {
                raw.reserve(total + tpl_prefix_.source().size() + tpl_suffix_.source().size() + 64);
                TplContext c = ctx_for(b, ch.key_row);
                c.row_count  = ch.count;
                tpl_prefix_.render(raw, c);
                raw.push('[');
                for (const auto &s : slices)
                    if (s.size()) raw.append(s.data(), s.size());
                raw.push(']');
                tpl_suffix_.render(raw, c);
                PreparedBody pb;
                pb.nrows    = ch.count;
                pb.rendered = true;
                if (gzip_) gzip_buf_parallel(raw.data(), raw.size(), pb.body);
                else pb.body = std::move(raw);
                submit_prepared(b, ch.key_row, pb);
                return;
            }
            raw.reserve(total);
            if (is_arr) raw.push('[');
            else if (hdr.size()) raw.append(hdr.data(), hdr.size());
            for (const auto &s : slices)
                if (s.size()) raw.append(s.data(), s.size());
            if (is_arr) raw.push(']');
            PreparedBody pb;
            finalize_raw_body(b, ch.key_row, raw, ch.count, pb, true);
            submit_prepared(b, ch.key_row, pb);
            return;
        }
        // Exceeded max_bytes_: fall back to byte-bounded splitting.
        std::vector<PreparedBody> prepared;
        encode_chunk(b, ch, prepared, true);
        for (auto &pb : prepared) submit_prepared(b, ch.key_row, pb);
    }

    void init_pending(bool is_arr) {
        pending_raw_.clear();
        const size_t tpl_extra = tpl_inline_ ? (tpl_prefix_.source().size() + tpl_suffix_.source().size() + 64) : 64;
        size_t       init_cap  = (size_t)std::min<uint64_t>(max_rows_ * 256 + tpl_extra, max_bytes_ + tpl_extra);
        if (est_raw_bytes_ > init_cap) init_cap = est_raw_bytes_;
        pending_raw_.reserve(init_cap);
        if (tpl_inline_) {
            TplContext c = ctx_for(nullptr, 0);
            tpl_prefix_.render(pending_raw_, c);
            pending_prefix_len_ = pending_raw_.size();
            pending_raw_.push('[');
        } else {
            pending_prefix_len_ = 0;
            if (is_arr) pending_raw_.push('[');
            else if (format_ == BodyFormat::Csv && csv_header_)
                csv_encode_header(fields_.data(), (uint32_t)fields_.size(), csv_, pending_raw_);
        }
    }

    void flush_pending() {
        if (pending_rows_ == 0) return;
        const bool is_arr = (format_ == BodyFormat::JsonArray || format_ == BodyFormat::Template);
        if (is_arr) pending_raw_.push(']');
        const size_t body_len = pending_raw_.size() - pending_prefix_len_;
        if (pending_rows_ >= max_rows_ || body_len >= max_bytes_) {
            const size_t tpl_extra = tpl_inline_ ? (tpl_prefix_.source().size() + tpl_suffix_.source().size() + 64) : 64;
            size_t       cap       = std::min<size_t>(pending_raw_.size() + tpl_extra + 4096,
                                                      (size_t)max_bytes_ + tpl_extra + 256);
            if (cap > est_raw_bytes_) est_raw_bytes_ = cap;
        }
        PreparedBody pb;
        if (tpl_inline_) {
            TplContext c = ctx_for(nullptr, 0);
            c.row_count  = pending_rows_;
            tpl_suffix_.render(pending_raw_, c);
            pb.nrows    = pending_rows_;
            pb.rendered = true;
            if (gzip_) {
                gzip_buf_parallel(pending_raw_.data(), pending_raw_.size(), pb.body);
                pending_raw_.clear();
            } else {
                pb.body = std::move(pending_raw_);
            }
        } else {
            finalize_raw_body(nullptr, 0, pending_raw_, pending_rows_, pb, true);
            pending_raw_.clear();
        }
        pending_rows_       = 0;
        pending_prefix_len_ = 0;
        submit_prepared(nullptr, 0, pb);
    }

    void append_coalesced_rows(const fbmdr_batch *b, uint64_t begin, uint64_t count) {
        const bool is_arr = (format_ == BodyFormat::JsonArray || format_ == BodyFormat::Template);
        uint64_t   i      = 0;
        while (i < count) {
            if (pending_rows_ == 0) init_pending(is_arr);
            size_t before = pending_raw_.size();
            encode_row(b, begin + i, pending_raw_, pending_rows_ == 0);
            size_t check_sz = (pending_raw_.size() - pending_prefix_len_) + (is_arr ? 1 : 0);
            if (check_sz > max_bytes_ && pending_rows_ > 0) {
                pending_raw_.resize(before);
                flush_pending();
                continue;
            }
            ++pending_rows_;
            ++i;
            if (pending_rows_ >= max_rows_ || check_sz >= max_bytes_) {
                flush_pending();
            }
        }
    }

    void append_coalesced(const fbmdr_batch *b, uint64_t begin, uint64_t count) {
        if (count < 256 || max_rows_ < 128 || max_bytes_ < 32768) {
            append_coalesced_rows(b, begin, count);
            return;
        }
        const bool   is_arr   = (format_ == BodyFormat::JsonArray || format_ == BodyFormat::Template);
        const size_t close_sz = is_arr ? 1 : 0;
        uint64_t     off      = 0;
        while (off < count) {
            uint64_t wcount = std::min<uint64_t>(count - off, 4096);
            if (wcount < 256) {
                append_coalesced_rows(b, begin + off, wcount);
                break;
            }
            // Encode slices in parallel, then memcpy whole slices that fit within
            // max_rows_/max_bytes_ and only split per-row on boundary crossings.
            const size_t parts = std::min<size_t>((size_t)((wcount + 127) / 128), 32);
            if (coalesce_slices_.size() < parts) coalesce_slices_.resize(parts);
            struct Ctx {
                const HttpReporter *self;
                const fbmdr_batch  *b;
                uint64_t            wbegin;
                uint64_t            wcount;
                size_t              parts;
                bool                is_arr;
                std::vector<Buf>   *slices;
            } ctx{this, b, begin + off, wcount, parts, is_arr, &coalesce_slices_};
            host()->parallel_for(
                parts,
                [](void *p, uint64_t lo, uint64_t hi, uint32_t) {
                    Ctx *c = (Ctx *)p;
                    for (uint64_t s = lo; s < hi; ++s) {
                        uint64_t rb  = c->wbegin + c->wcount * s / c->parts;
                        uint64_t re  = c->wbegin + c->wcount * (s + 1) / c->parts;
                        Buf     &out = (*c->slices)[(size_t)s];
                        out.clear();
                        out.reserve((size_t)((re - rb) * 128));
                        RowSel sel;
                        sel.begin = rb;
                        sel.end   = re;
                        if (c->is_arr) {
                            c->self->json_.encode_rows(c->b, sel, ",", out);
                        } else if (c->self->format_ == BodyFormat::Ndjson) {
                            c->self->json_.encode_rows(c->b, sel, "\n", out);
                            out.push('\n');
                        } else if (c->self->format_ == BodyFormat::Csv) {
                            csv_encode_rows(c->b, sel, c->self->csv_, out);
                        }
                    }
                },
                &ctx);

            for (size_t s = 0; s < parts; ++s) {
                uint64_t   rb    = begin + off + wcount * s / parts;
                uint64_t   re    = begin + off + wcount * (s + 1) / parts;
                uint64_t   nrows = re - rb;
                const Buf &sb    = coalesce_slices_[s];
                if (pending_rows_ == 0) init_pending(is_arr);
                const size_t   sep_sz   = (is_arr && pending_rows_ > 0) ? 1 : 0;
                const uint64_t check_sz = (uint64_t)(pending_raw_.size() - pending_prefix_len_) +
                                          sep_sz + sb.size() + close_sz;
                if (pending_rows_ + nrows <= max_rows_ && check_sz <= max_bytes_) {
                    if (sep_sz) pending_raw_.push(',');
                    pending_raw_.append(sb.data(), sb.size());
                    pending_rows_ += nrows;
                    if (pending_rows_ >= max_rows_ || check_sz >= max_bytes_) {
                        flush_pending();
                    }
                } else {
                    append_coalesced_rows(b, rb, nrows);
                }
            }
            off += wcount;
        }
    }

    // Encode and submit a list of chunks, using parallel_for for multi-chunk waves.
    void send_chunks(const fbmdr_batch *b, const std::vector<ChunkSpec> &chunks) {
        if (chunks.empty()) return;
        if (chunks.size() == 1) {
            if (chunks[0].count >= 256 && format_ != BodyFormat::None) {
                send_single_large_chunk(b, chunks[0]);
            } else {
                std::vector<PreparedBody> prepared;
                encode_chunk(b, chunks[0], prepared, true);
                for (auto &pb : prepared) submit_prepared(b, chunks[0].key_row, pb);
            }
            return;
        }
        // Process in bounded waves so encoding/compression overlaps with HTTP I/O
        // while keeping memory bounded.
        const size_t wave = (size_t)std::max(concurrency_ * 2, 16);
        for (size_t w = 0; w < chunks.size(); w += wave) {
            size_t wn = std::min(wave, chunks.size() - w);
            std::vector<std::vector<PreparedBody>> wave_out(wn);
            if (wn == 1) {
                encode_chunk(b, chunks[w], wave_out[0], true);
            } else {
                struct Ctx {
                    HttpReporter                           *self;
                    const fbmdr_batch                      *b;
                    const ChunkSpec                        *chunks;
                    std::vector<std::vector<PreparedBody>> *out;
                } ctx{this, b, chunks.data() + w, &wave_out};
                host()->parallel_for(
                    wn,
                    [](void *p, uint64_t lo, uint64_t hi, uint32_t) {
                        Ctx *c = (Ctx *)p;
                        for (uint64_t i = lo; i < hi; ++i)
                            c->self->encode_chunk(c->b, c->chunks[i], (*c->out)[i], false);
                    },
                    &ctx);
            }
            for (size_t k = 0; k < wn; ++k) {
                for (auto &pb : wave_out[k]) submit_prepared(b, chunks[w + k].key_row, pb);
            }
            check_failed();
        }
    }

    void submit_prepared(const fbmdr_batch *b, uint64_t key_row, PreparedBody &pb) {
        auto       req = std::make_unique<HttpRequest>();
        TplContext c   = ctx_for(b, key_row);
        c.row_count    = pb.nrows;
        req->method    = method_;
        req->url       = url_tpl_.render_string(c);
        for (const auto &h : header_tpls_) req->headers.push_back(h.first + ": " + h.second.render_string(c));
        if (!pb.rendered && format_ == BodyFormat::Template && tpl_uses_req_idx_) {
            c.rows     = pb.body.data() ? pb.body.data() : "";
            c.rows_len = pb.body.size();
            Buf rendered;
            rendered.reserve(pb.body.size() + 64);
            body_tpl_.render(rendered, c);
            if (gzip_) {
                gzip_buf_parallel(rendered.data(), rendered.size(), req->body);
            } else {
                req->body = std::move(rendered);
            }
        } else {
            req->body = std::move(pb.body);
        }
        submit_request(std::move(req), pb.nrows);
    }

    // per_row mode
    void send_row(const fbmdr_batch *b, uint64_t row) {
        auto       req = std::make_unique<HttpRequest>();
        TplContext c   = ctx_for(b, row);
        c.row_count    = 1;
        req->method    = method_;
        req->url       = url_tpl_.render_string(c);
        for (const auto &h : header_tpls_) req->headers.push_back(h.first + ": " + h.second.render_string(c));
        Buf body;
        switch (format_) {
        case BodyFormat::JsonObject: json_.encode_row(b, row, body); break;
        case BodyFormat::JsonArray:
            body.push('[');
            json_.encode_row(b, row, body);
            body.push(']');
            break;
        case BodyFormat::Ndjson:
            json_.encode_row(b, row, body);
            body.push('\n');
            break;
        case BodyFormat::Csv: {
            if (csv_header_) csv_encode_header(fields_.data(), (uint32_t)fields_.size(), csv_, body);
            RowSel sel;
            sel.begin = row, sel.end = row + 1;
            csv_encode_rows(b, sel, csv_, body);
            break;
        }
        case BodyFormat::Form:
            for (uint32_t f = 0; f < b->num_columns; ++f) {
                if (fbmdr_column_is_null(&b->columns[f], row)) continue;
                if (body.size()) body.push('&');
                append_url_encoded(body, b->columns[f].name, std::strlen(b->columns[f].name));
                body.push('=');
                Buf v;
                append_text_value(v, b->columns[f], row);
                append_url_encoded(body, v.data(), v.size());
            }
            break;
        case BodyFormat::Template: {
            Buf arr;
            arr.push('[');
            json_.encode_row(b, row, arr);
            arr.push(']');
            c.rows     = arr.data();
            c.rows_len = arr.size();
            body_tpl_.render(body, c);
            break;
        }
        case BodyFormat::None: break;
        }
        if (gzip_) {
            auto d = deflaters_.acquire();
            gzip_buf(body.data(), body.size(), *d, req->body);
        } else {
            req->body = std::move(body);
        }
        submit_request(std::move(req), 1);
    }

    void submit_request(std::unique_ptr<HttpRequest> req, uint64_t nrows) {
        req->timeout_ms = timeout_;
        req->rows       = nrows;
        ++request_index_;
        {
            std::lock_guard<std::mutex> lock(mu_);
            stats_.bytes_written += req->body.size();
        }
        engine_->add(std::move(req));
    }

    void on_done(const HttpRequest &r, const HttpResult &res, bool ok) {
        std::lock_guard<std::mutex> lock(mu_);
        stats_.requests++;
        if (ok) {
            stats_.rows_written += r.rows;
            return;
        }
        stats_.failures += r.rows;
        std::string why = res.status ? "HTTP " + std::to_string(res.status) : "transport error: " + res.error;
        if (!res.body.empty() && res.status) why += ": " + res.body.substr(0, 200);
        log(FBMDR_LOG_WARN, "http request to " + r.url + " failed after " + std::to_string(r.attempt) + " attempt(s): " + why);
        if (on_failure_ == 0 && !failed_) {
            failed_   = true;
            fail_msg_ = "request to " + r.url + " failed: " + why;
        } else if (on_failure_ == 2) {
            std::string line = "{\"url\":";
            json_quote(line, r.url.data(), r.url.size());
            line += ",\"status\":" + std::to_string(res.status) + ",\"rows\":" + std::to_string(r.rows) + ",\"body\":";
            if (gzip_) json_quote(line, "<gzip>", 6);
            else json_quote(line, r.body.data() ? r.body.data() : "", r.body.size());
            line += "}\n";
            dead_letter_.write(line.data(), line.size());
        }
    }

    std::vector<fbmdr_field>                       fields_;
    std::string                                    method_;
    Template                                       url_tpl_, body_tpl_, tpl_prefix_, tpl_suffix_;
    std::vector<std::pair<std::string, Template>>  header_tpls_;
    BodyFormat                                     format_            = BodyFormat::JsonArray;
    bool                                           per_row_           = false;
    bool                                           csv_header_        = true;
    bool                                           gzip_              = false;
    int                                            compression_level_ = 1;
    bool                                           row_dependent_     = false;
    bool                                           tpl_uses_req_idx_  = false;
    bool                                           tpl_inline_        = false;
    int                                            concurrency_       = 4;
    uint64_t                                       max_rows_ = 10000, max_bytes_ = 16 << 20;
    uint32_t                                       timeout_    = 60000;
    int                                            on_failure_ = 0;
    JsonEncoder                                    json_;
    CsvOptions                                     csv_;
    DeflaterPool                                   deflaters_;
    std::unique_ptr<HttpEngine>                    engine_;
    FileWriter                                     dead_letter_;
    uint64_t                                       batch_index_ = 0, request_index_ = 0;
    Buf                                            pending_raw_;
    uint64_t                                       pending_rows_       = 0;
    size_t                                         pending_prefix_len_ = 0;
    size_t                                         est_raw_bytes_      = 0;
    std::vector<Buf>                               coalesce_slices_;
    std::mutex                                     mu_;
    fbmdr_reporter_stats                           stats_{};
    bool                                           failed_ = false;
    std::string                                    fail_msg_;
};

} // namespace fbmdr

FBMDR_BUILTIN_REPORTER(http, fbmdr::HttpReporter, 0)
