// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// JSONPath subset used in configs: $, .key, ['key'], ["key"], [n], [*].
#pragma once

#include "core/common.h"

#include <string>
#include <vector>

namespace fbmdr {

struct PathStep {
    enum Kind { Key, Index, Wildcard } kind = Key;
    std::string key;
    uint64_t    index = 0;
};

// Throws Error(FBMDR_ERR_CONFIG). A leading "$" is optional.
std::vector<PathStep> parse_path(const std::string &text);
std::string           path_to_string(const std::vector<PathStep> &path);

} // namespace fbmdr
