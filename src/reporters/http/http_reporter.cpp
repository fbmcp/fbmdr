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
//   batch.max_rows     rows per request, default 1000
//   batch.max_bytes    body bytes per request, default 1 MiB
//   compression    "none" (default) or "gzip"
//   concurrency    requests in flight, default 4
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

void gzip(const std::string &in, std::string &out) {
    Buf      z;
    Deflater d(6);
    d.compress(in.data(), in.size(), true, z);
    uint32_t crc = crc32_update(0, in.data(), in.size());
    out.clear();
    const unsigned char hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
    out.append((const char *)hdr, 10);
    out.append(z.data() ? z.data() : "", z.size());
    uint32_t isz = (uint32_t)in.size();
    for (int i = 0; i < 4; ++i) out.push_back((char)((crc >> (8 * i)) & 0xff));
    for (int i = 0; i < 4; ++i) out.push_back((char)((isz >> (8 * i)) & 0xff));
}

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
        gzip_ = o.string("compression", "none") == "gzip";
        if (gzip_) header_tpls_.emplace_back("Content-Encoding", Template::compile("gzip", F, NF, TplEscape::Raw));
        row_dependent_ = url_tpl_.uses_row_fields();
        for (const auto &h : header_tpls_) row_dependent_ = row_dependent_ || h.second.uses_row_fields();

        max_rows_  = (uint64_t)std::max<int64_t>(1, o.integer("batch.max_rows", 1000));
        max_bytes_ = (uint64_t)std::max<int64_t>(1024, o.integer("batch.max_bytes", 1 << 20));
        timeout_   = (uint32_t)o.integer("timeout_ms", 30000);

        HttpPolicy pol;
        pol.concurrency      = (int)o.integer("concurrency", 4);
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
        if (per_row_) {
            for (uint64_t r = 0; r < n; ++r) {
                std::vector<uint32_t> one{(uint32_t)r};
                send_rows(b, one.data(), 1, r);
            }
        } else if (!row_dependent_) {
            std::vector<uint32_t> all(n);
            for (uint64_t r = 0; r < n; ++r) all[r] = (uint32_t)r;
            send_grouped(b, all, 0);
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
            for (auto &g : groups) send_grouped(b, g, g[0]);
        }
        check_failed();
    }

    void flush() override {
        engine_->drain();
        check_failed();
    }

    void close(fbmdr_reporter_stats &st) override {
        engine_->drain();
        std::lock_guard<std::mutex> lock(mu_);
        st = stats_;
        dead_letter_.close();
        if (failed_ && on_failure_ == 0) throw ReporterError(fail_msg_, FBMDR_ERR_HTTP);
    }

private:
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

    // Encode one row in the body format (batch mode).
    void encode_row(const fbmdr_batch *b, uint32_t r, Buf &out, bool first) {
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

    // Batch mode: rows of one group, split by max_rows / max_bytes.
    void send_grouped(const fbmdr_batch *b, const std::vector<uint32_t> &rows, uint64_t key_row) {
        size_t i = 0;
        while (i < rows.size()) {
            Buf      body;
            size_t   start = i;
            bool     first = true;
            while (i < rows.size() && i - start < max_rows_) {
                size_t before = body.size();
                encode_row(b, rows[i], body, first);
                if (body.size() > max_bytes_ && i > start) { // row does not fit: next request
                    body.resize(before);
                    break;
                }
                first = false;
                ++i;
            }
            send_body(b, key_row, body, i - start);
        }
    }

    void send_body(const fbmdr_batch *b, uint64_t key_row, Buf &rows_buf, uint64_t nrows) {
        auto       req = std::make_unique<HttpRequest>();
        TplContext c   = ctx_for(b, key_row);
        c.row_count    = nrows;
        req->method    = method_;
        req->url       = url_tpl_.render_string(c);
        for (const auto &h : header_tpls_) req->headers.push_back(h.first + ": " + h.second.render_string(c));
        std::string body;
        switch (format_) {
        case BodyFormat::JsonArray:
            body.reserve(rows_buf.size() + 2);
            body.push_back('[');
            body.append(rows_buf.data() ? rows_buf.data() : "", rows_buf.size());
            body.push_back(']');
            break;
        case BodyFormat::Ndjson: body.assign(rows_buf.data() ? rows_buf.data() : "", rows_buf.size()); break;
        case BodyFormat::Csv: {
            Buf h;
            if (csv_header_) csv_encode_header(fields_.data(), (uint32_t)fields_.size(), csv_, h);
            body.assign(h.data() ? h.data() : "", h.size());
            body.append(rows_buf.data() ? rows_buf.data() : "", rows_buf.size());
            break;
        }
        case BodyFormat::Template: {
            Buf arr;
            arr.push('[');
            arr.append(rows_buf.data() ? rows_buf.data() : "", rows_buf.size());
            arr.push(']');
            c.rows     = arr.data();
            c.rows_len = arr.size();
            body       = body_tpl_.render_string(c);
            break;
        }
        default: break;
        }
        finish_request(std::move(req), body, nrows);
    }

    // per_row mode
    void send_rows(const fbmdr_batch *b, const uint32_t *rows, size_t n, uint64_t row) {
        auto       req = std::make_unique<HttpRequest>();
        TplContext c   = ctx_for(b, row);
        c.row_count    = n;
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
        finish_request(std::move(req), std::string(body.data() ? body.data() : "", body.size()), n);
    }

    void finish_request(std::unique_ptr<HttpRequest> req, const std::string &body, uint64_t nrows) {
        if (gzip_) gzip(body, req->body);
        else req->body = body;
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
            std::string b = gzip_ ? std::string("<gzip>") : r.body;
            json_quote(line, b.data(), b.size());
            line += "}\n";
            dead_letter_.write(line.data(), line.size());
        }
    }

    std::vector<fbmdr_field>                       fields_;
    std::string                                    method_;
    Template                                       url_tpl_, body_tpl_;
    std::vector<std::pair<std::string, Template>>  header_tpls_;
    BodyFormat                                     format_     = BodyFormat::JsonArray;
    bool                                           per_row_    = false;
    bool                                           csv_header_ = true;
    bool                                           gzip_       = false;
    bool                                           row_dependent_ = false;
    uint64_t                                       max_rows_ = 1000, max_bytes_ = 1 << 20;
    uint32_t                                       timeout_  = 30000;
    int                                            on_failure_ = 0;
    JsonEncoder                                    json_;
    CsvOptions                                     csv_;
    std::unique_ptr<HttpEngine>                    engine_;
    FileWriter                                     dead_letter_;
    uint64_t                                       batch_index_ = 0, request_index_ = 0;
    std::mutex                                     mu_;
    fbmdr_reporter_stats                           stats_{};
    bool                                           failed_ = false;
    std::string                                    fail_msg_;
};

} // namespace fbmdr

FBMDR_BUILTIN_REPORTER(http, fbmdr::HttpReporter, 0)
