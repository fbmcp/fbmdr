// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Fuzzes the config parser: JSON, the records path, the schema and the reporter list. Configs can come from a
// server (fbmcp-w's remote sync), so a malformed one must end in Error, never a crash.
#include "config.h"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    try {
        fbmdr::Config c = fbmdr::parse_config(reinterpret_cast<const char *>(data), size);
        (void)c;
    } catch (const fbmdr::Error &) {
    }
    return 0;
}
