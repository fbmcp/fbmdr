// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Test plugin built with the C++ SDK. Exports two reporters:
//   test_counter  writes "rows batches sum(id) ordered" to options.out on close
//   test_thrower  throws from open() or from write() (options.when)
#include <fbmdr.hpp>

#include <cstdio>

class Counter : public fbmdr::Reporter {
public:
    void open(const fbmdr::Init &init) override {
        out_ = init.options().required_string("out");
        id_  = -1;
        for (uint32_t i = 0; i < init.num_fields(); ++i)
            if (std::string(init.field(i).name) == "id") id_ = (int)i;
    }
    void write(const fbmdr::BatchView &b) override {
        if (b.first_row() != rows_ || b.index() != batches_) ordered_ = false;
        if (id_ >= 0) {
            fbmdr::ColumnView c = b.column((uint32_t)id_);
            for (uint64_t r = 0; r < b.rows(); ++r) sum_ += c.is_null(r) ? 0 : c.i64(r);
        }
        rows_ += b.rows();
        ++batches_;
    }
    void close(fbmdr_reporter_stats &st) override {
        FILE *f = std::fopen(out_.c_str(), "w");
        if (!f) throw fbmdr::ReporterError("cannot write " + out_, FBMDR_ERR_IO);
        std::fprintf(f, "%llu %llu %lld %d\n", (unsigned long long)rows_, (unsigned long long)batches_, (long long)sum_, ordered_ ? 1 : 0);
        std::fclose(f);
        st.rows_written = rows_;
    }

private:
    std::string out_;
    int         id_      = -1;
    uint64_t    rows_    = 0;
    uint64_t    batches_ = 0;
    int64_t     sum_     = 0;
    bool        ordered_ = true;
};

class Thrower : public fbmdr::Reporter {
public:
    void open(const fbmdr::Init &init) override {
        when_ = init.options().string("when", "open");
        if (when_ == "open") throw std::runtime_error("thrower: refusing to open");
    }
    void write(const fbmdr::BatchView &) override { throw std::runtime_error("thrower: refusing to write"); }
    std::string when_;
};

FBMDR_EXPORT_REPORTERS(fbmdr::vtable_for<Counter>("test_counter"), fbmdr::vtable_for<Thrower>("test_thrower"))
