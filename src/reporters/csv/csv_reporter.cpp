// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// CSV reporter (RFC 4180).
//
// Options:
//   path        output file, "-" for stdout (required)
//   delimiter   one character, default ","   ("\t" or "tab" for TSV)
//   quote       one character, default "\""
//   header      write a header row, default true
//   null        text written for nulls, default ""
//   newline     "lf" (default) or "crlf"
//   quote_all   quote every field, default false
//   bool_as_int write 1/0 instead of true/false, default false
//   append      append to an existing file (no header), default false
// Text that starts with = + - @ tab or CR always gets a ' in front, so spreadsheets do not run it as a formula
// (CSV injection, encode.h). No option turns this off.
#include "reporters/builtin.h"

namespace fbmdr {

class CsvReporter : public Reporter {
public:
    void open(const Init &init) override {
        const Options &o = init.options();
        opts_.delimiter  = single_char_option(o, "delimiter", ',');
        opts_.quote      = single_char_option(o, "quote", '"');
        opts_.null_text  = o.string("null", "");
        opts_.newline    = o.string("newline", "lf") == "crlf" ? "\r\n" : "\n";
        opts_.quote_all  = o.boolean("quote_all", false);
        opts_.bool_as_int = o.boolean("bool_as_int", false);
        bool append      = o.boolean("append", false);
        out_.open(o.required_string("path"), append);
        if (o.boolean("header", true) && !append) {
            Buf h;
            std::vector<fbmdr_field> f(init.raw()->fields, init.raw()->fields + init.num_fields());
            csv_encode_header(f.data(), (uint32_t)f.size(), opts_, h);
            out_.write(h.data(), h.size());
        }
    }

    void write(const BatchView &b) override {
        const fbmdr_batch *raw = b.raw();
        auto &bufs = enc_.run(host(), b.rows(), [&](uint64_t rb, uint64_t re, Buf &out) {
            RowSel sel;
            sel.begin = rb, sel.end = re;
            csv_encode_rows(raw, sel, opts_, out);
        });
        out_.write_bufs(bufs.data(), bufs.size());
        rows_ += b.rows();
    }

    void close(fbmdr_reporter_stats &st) override {
        st.rows_written  = rows_;
        st.bytes_written = out_.bytes_written();
        out_.close();
    }

private:
    CsvOptions      opts_;
    FileWriter      out_;
    ParallelEncoder enc_;
    uint64_t        rows_ = 0;
};

} // namespace fbmdr

FBMDR_BUILTIN_REPORTER(csv, fbmdr::CsvReporter, 0)
