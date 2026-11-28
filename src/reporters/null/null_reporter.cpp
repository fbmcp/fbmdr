// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Null reporter: counts rows and discards them. Useful for benchmarking the
// parse path and for dry runs that only validate input against the schema.
#include "reporters/builtin.h"

namespace fbmdr {

class NullReporter : public Reporter {
public:
    void write(const BatchView &b) override { rows_ += b.rows(); }
    void close(fbmdr_reporter_stats &st) override { st.rows_written = rows_; }

private:
    uint64_t rows_ = 0;
};

} // namespace fbmdr

FBMDR_BUILTIN_REPORTER(null, fbmdr::NullReporter, 0)
