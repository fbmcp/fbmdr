// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Excel (.xlsx) reporter.
//
// Streams worksheet XML straight into the zip file: no shared strings table
// (strings are inline), nothing is kept per row, so memory stays flat for any
// number of rows. Each batch is turned into XML and deflated in parallel
// slices. A new sheet starts automatically at Excel's 1,048,576 row limit.
//
// Options:
//   path           output file (required)
//   sheet          sheet name, default "Report" (later sheets get _2, _3, ...)
//   header         write a bold header row, default true
//   freeze_header  freeze the header row, default true
//   compression    deflate level 1-9, default 1 (fastest)
//   max_rows_per_sheet  default 1048576 (Excel's limit, header included)
#include "reporters/builtin.h"

#include "core/numbers.h"
#include "encode/zip_writer.h"

#include <cmath>
#include <cstring>

namespace fbmdr {

namespace {

const char kXmlHead[] = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
const char kNsMain[]  = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
const char kNsRel[]   = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";

std::string col_letters(uint32_t idx) {
    std::string s;
    uint32_t    n = idx + 1;
    while (n) {
        uint32_t r = (n - 1) % 26;
        s.insert(s.begin(), (char)('A' + r));
        n = (n - 1) / 26;
    }
    return s;
}

std::string sanitize_sheet_name(std::string s) {
    for (char &c : s)
        if (c == '[' || c == ']' || c == ':' || c == '*' || c == '?' || c == '/' || c == '\\') c = '_';
    if (s.empty()) s = "Report";
    if (s.size() > 31) s.resize(31);
    return s;
}

std::string xml_escape_attr(const std::string &s) {
    Buf b;
    append_xml_text(b, s.data(), s.size());
    return std::string(b.data() ? b.data() : "", b.size());
}

// Longest prefix of at most max bytes that ends on a UTF-8 boundary.
size_t utf8_cut(const char *s, size_t n, size_t max) {
    if (n <= max) return n;
    size_t k = max;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) --k;
    return k;
}

} // namespace

class XlsxReporter : public Reporter {
public:
    void open(const Init &init) override {
        const Options &o = init.options();
        path_            = o.required_string("path");
        sheet_base_      = sanitize_sheet_name(o.string("sheet", "Report"));
        header_          = o.boolean("header", true);
        freeze_          = o.boolean("freeze_header", true) && header_;
        level_           = (int)o.integer("compression", 1);
        if (level_ < 1 || level_ > 9) throw ReporterError("compression must be 1..9", FBMDR_ERR_CONFIG);
        max_rows_ = (uint64_t)o.integer("max_rows_per_sheet", 1048576);
        if (max_rows_ < 2 || max_rows_ > 1048576) throw ReporterError("max_rows_per_sheet must be 2..1048576", FBMDR_ERR_CONFIG);
        for (uint32_t i = 0; i < init.num_fields(); ++i) {
            names_.push_back(init.field(i).name);
            letters_.push_back(col_letters(i));
        }
        zip_ = std::make_unique<ZipWriter>(level_);
        zip_->open(path_);
        start_sheet();
    }

    void write(const BatchView &b) override {
        const fbmdr_batch *raw = b.raw();
        uint64_t           r   = 0;
        while (r < b.rows()) {
            if (sheet_rows_ >= max_rows_ || sheet_bytes_ > (3ull << 30)) {
                end_sheet();
                start_sheet();
            }
            uint64_t take = std::min<uint64_t>(b.rows() - r, max_rows_ - sheet_rows_);
            write_rows(raw, r, r + take);
            r += take;
        }
        rows_ += b.rows();
    }

    void close(fbmdr_reporter_stats &st) override {
        if (!zip_) return;
        end_sheet();
        write_package();
        zip_->close();
        st.rows_written  = rows_;
        st.bytes_written = zip_->bytes_written();
        zip_.reset();
    }

private:
    struct Slice {
        Buf                       xml;
        Buf                       z;
        uint32_t                  crc = 0;
        std::unique_ptr<Deflater> d;
    };

    void start_sheet() {
        ++sheets_;
        sheet_rows_  = 0;
        sheet_bytes_ = 0;
        zip_->begin_entry("xl/worksheets/sheet" + std::to_string(sheets_) + ".xml");
        Buf h;
        h.append(kXmlHead);
        h.append("<worksheet xmlns=\"");
        h.append(kNsMain);
        h.append("\" xmlns:r=\"");
        h.append(kNsRel);
        h.append("\">");
        if (freeze_)
            h.append("<sheetViews><sheetView workbookViewId=\"0\"><pane ySplit=\"1\" topLeftCell=\"A2\" "
                     "activePane=\"bottomLeft\" state=\"frozen\"/></sheetView></sheetViews>");
        h.append("<sheetData>");
        if (header_) {
            h.append("<row r=\"1\">");
            for (size_t c = 0; c < names_.size(); ++c) {
                h.append("<c r=\"");
                h.append(letters_[c]);
                h.append("1\" s=\"2\" t=\"inlineStr\"><is><t>");
                append_xml_text(h, names_[c].data(), names_[c].size());
                h.append("</t></is></c>");
            }
            h.append("</row>");
            sheet_rows_ = 1;
        }
        zip_->write_small(h.data(), h.size());
    }

    void end_sheet() {
        const char tail[] = "</sheetData></worksheet>";
        zip_->write_small(tail, sizeof(tail) - 1);
        zip_->end_entry();
    }

    void encode_row(const fbmdr_batch *b, uint64_t row, uint64_t sheet_row, Buf &out) {
        char rn[24];
        size_t rl = write_int64(rn, (int64_t)sheet_row);
        out.append("<row r=\"", 8);
        out.append(rn, rl);
        out.append("\">", 2);
        char num[48];
        for (uint32_t c = 0; c < b->num_columns; ++c) {
            const fbmdr_column &col = b->columns[c];
            if (fbmdr_column_is_null(&col, row)) continue;
            const std::string &L = letters_[c];
            auto cell_open = [&](const char *attrs) {
                out.append("<c r=\"", 6);
                out.append(L.data(), L.size());
                out.append(rn, rl);
                out.push('"');
                out.append(attrs);
                out.push('>');
            };
            switch (col.type) {
            case FBMDR_TYPE_STRING:
            case FBMDR_TYPE_JSON: {
                fbmdr_str s   = fbmdr_column_str(&col, row);
                size_t    n   = utf8_cut(s.ptr, (size_t)s.len, 32767);
                bool      pre = n > 0 && (s.ptr[0] == ' ' || s.ptr[n - 1] == ' ' || s.ptr[0] == '\n');
                cell_open(" t=\"inlineStr\"");
                out.append(pre ? "<is><t xml:space=\"preserve\">" : "<is><t>");
                append_xml_text(out, s.ptr, n);
                out.append("</t></is></c>");
                break;
            }
            case FBMDR_TYPE_BOOL:
                cell_open(" t=\"b\"");
                out.append(fbmdr_column_bool(&col, row) ? "<v>1</v></c>" : "<v>0</v></c>");
                break;
            case FBMDR_TYPE_TIMESTAMP: {
                cell_open(" s=\"1\"");
                size_t n = write_double(num, excel_serial_from_us(fbmdr_column_int64(&col, row)));
                out.append("<v>", 3);
                out.append(num, n);
                out.append("</v></c>", 8);
                break;
            }
            default: {
                size_t n;
                if (col.type == FBMDR_TYPE_INT32) n = write_int64(num, fbmdr_column_int32(&col, row));
                else if (col.type == FBMDR_TYPE_INT64) n = write_int64(num, fbmdr_column_int64(&col, row));
                else {
                    double v = col.type == FBMDR_TYPE_FLOAT32 ? (double)fbmdr_column_float32(&col, row) : fbmdr_column_float64(&col, row);
                    if (!std::isfinite(v)) continue;
                    n = write_double(num, v);
                }
                cell_open("");
                out.append("<v>", 3);
                out.append(num, n);
                out.append("</v></c>", 8);
            }
            }
        }
        out.append("</row>", 6);
    }

    void write_rows(const fbmdr_batch *b, uint64_t begin, uint64_t end) {
        const uint64_t rows  = end - begin;
        size_t         parts = rows >= 4096 ? (size_t)std::min<uint64_t>(rows / 2048, 64) : 1;
        while (slices_.size() < parts) slices_.push_back(std::make_unique<Slice>());
        struct Ctx {
            XlsxReporter      *self;
            const fbmdr_batch *b;
            uint64_t           begin, rows, first_sheet_row;
            size_t             parts;
        } ctx{this, b, begin, rows, sheet_rows_ + 1, parts};
        auto job = [](void *p, uint64_t lo, uint64_t hi, uint32_t) {
            Ctx *c = (Ctx *)p;
            for (uint64_t i = lo; i < hi; ++i) {
                Slice   &s  = *c->self->slices_[i];
                uint64_t rb = c->rows * i / c->parts, re = c->rows * (i + 1) / c->parts;
                s.xml.clear();
                s.z.clear();
                for (uint64_t r = rb; r < re; ++r) c->self->encode_row(c->b, c->begin + r, c->first_sheet_row + r, s.xml);
                s.crc = crc32_update(0, s.xml.data(), s.xml.size());
                if (!s.d) s.d = std::make_unique<Deflater>(c->self->level_);
                s.d->compress(s.xml.data(), s.xml.size(), false, s.z);
            }
        };
        if (parts == 1) job(&ctx, 0, 1, 0);
        else host()->parallel_for(parts, job, &ctx);
        for (size_t i = 0; i < parts; ++i) {
            Slice &s = *slices_[i];
            zip_->write_compressed(s.z, s.crc, s.xml.size());
            sheet_bytes_ += s.xml.size();
        }
        sheet_rows_ += rows;
    }

    void write_package() {
        auto add = [&](const std::string &name, const std::string &body) {
            zip_->begin_entry(name);
            zip_->write_small(body.data(), body.size());
            zip_->end_entry();
        };
        std::string ct = std::string(kXmlHead) +
                         "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
                         "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
                         "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
                         "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
                         "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>";
        for (unsigned i = 1; i <= sheets_; ++i)
            ct += "<Override PartName=\"/xl/worksheets/sheet" + std::to_string(i) +
                  ".xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>";
        ct += "</Types>";
        add("[Content_Types].xml", ct);
        add("_rels/.rels", std::string(kXmlHead) +
                               "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                               "<Relationship Id=\"rId1\" Type=\"" + kNsRel +
                               "/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>");
        std::string wb = std::string(kXmlHead) + "<workbook xmlns=\"" + kNsMain + "\" xmlns:r=\"" + kNsRel + "\"><sheets>";
        std::string rels = std::string(kXmlHead) + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
        for (unsigned i = 1; i <= sheets_; ++i) {
            std::string name = i == 1 ? sheet_base_ : sanitize_sheet_name(sheet_base_.substr(0, 26) + "_" + std::to_string(i));
            wb += "<sheet name=\"" + xml_escape_attr(name) + "\" sheetId=\"" + std::to_string(i) + "\" r:id=\"rId" + std::to_string(i) + "\"/>";
            rels += "<Relationship Id=\"rId" + std::to_string(i) + "\" Type=\"" + kNsRel +
                    "/worksheet\" Target=\"worksheets/sheet" + std::to_string(i) + ".xml\"/>";
        }
        wb += "</sheets></workbook>";
        rels += "<Relationship Id=\"rId" + std::to_string(sheets_ + 1) + "\" Type=\"" + kNsRel +
                "/styles\" Target=\"styles.xml\"/></Relationships>";
        add("xl/workbook.xml", wb);
        add("xl/_rels/workbook.xml.rels", rels);
        add("xl/styles.xml",
            std::string(kXmlHead) + "<styleSheet xmlns=\"" + kNsMain + "\">"
            "<numFmts count=\"1\"><numFmt numFmtId=\"164\" formatCode=\"yyyy-mm-dd hh:mm:ss\"/></numFmts>"
            "<fonts count=\"2\"><font><sz val=\"11\"/><name val=\"Calibri\"/></font>"
            "<font><b/><sz val=\"11\"/><name val=\"Calibri\"/></font></fonts>"
            "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
            "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
            "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
            "<cellXfs count=\"3\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
            "<xf numFmtId=\"164\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/>"
            "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\"/></cellXfs>"
            "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles>"
            "</styleSheet>");
    }

    std::string                         path_, sheet_base_;
    bool                                header_ = true, freeze_ = true;
    int                                 level_  = 1;
    uint64_t                            max_rows_ = 1048576;
    std::vector<std::string>            names_, letters_;
    std::unique_ptr<ZipWriter>          zip_;
    std::vector<std::unique_ptr<Slice>> slices_;
    unsigned                            sheets_      = 0;
    uint64_t                            sheet_rows_  = 0;
    uint64_t                            sheet_bytes_ = 0;
    uint64_t                            rows_        = 0;
};

} // namespace fbmdr

FBMDR_BUILTIN_REPORTER(xlsx, fbmdr::XlsxReporter, 0)
