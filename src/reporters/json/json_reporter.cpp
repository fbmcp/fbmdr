// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// JSON reporter.
//
// Options:
//   path    output file, "-" for stdout (required)
//   layout  "ndjson" (one object per line, default) or "array" ([{..},{..}])
#include "reporters/builtin.h"

namespace fbmdr {

class JsonReporter : public Reporter {
public:
    void open(const Init &init) override {
        const Options &o = init.options();
        std::string layout = o.string("layout", "ndjson");
        if (layout == "array") array_ = true;
        else if (layout != "ndjson" && layout != "jsonl") throw ReporterError("layout must be ndjson or array", FBMDR_ERR_CONFIG);
        out_.open(o.required_string("path"));
        if (array_) out_.write("[\n", 2);
    }

    void write(const BatchView &b) override {
        const fbmdr_batch *raw = b.raw();
        if (enc_.keys.empty()) enc_.init(raw->columns, raw->num_columns);
        const char *sep    = array_ ? ",\n" : "\n";
        auto       &bufs   = par_.run(host(), b.rows(), [&](uint64_t rb, uint64_t re, Buf &out) {
            RowSel sel;
            sel.begin = rb, sel.end = re;
            // Separator before every row except the very first of the output.
            bool lead = array_ ? (rows_ > 0 || rb > 0) : false;
            if (lead) out.append(sep, 2);
            enc_.encode_rows(raw, sel, sep, out);
            if (!array_) out.push('\n');
        });
        out_.write_bufs(bufs.data(), bufs.size());
        rows_ += b.rows();
    }

    void close(fbmdr_reporter_stats &st) override {
        if (array_) out_.write("\n]\n", 3);
        st.rows_written  = rows_;
        st.bytes_written = out_.bytes_written();
        out_.close();
    }

private:
    bool            array_ = false;
    JsonEncoder     enc_;
    FileWriter      out_;
    ParallelEncoder par_;
    uint64_t        rows_ = 0;
};

} // namespace fbmdr

FBMDR_BUILTIN_REPORTER(json, fbmdr::JsonReporter, 0)
