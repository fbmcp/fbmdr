// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Reporter registry: built-in, plugin-loaded and host-registered reporters.
#pragma once

#include "core/common.h"

#include <memory>
#include <string>
#include <vector>

namespace fbmdr {

// Throws Error(FBMDR_ERR_ABI / FBMDR_ERR_INVALID_ARG) when vt is unusable.
void validate_vtable(const fbmdr_reporter_vtable *vt, const std::string &origin);

class Registry {
public:
    Registry();
    ~Registry();
    Registry(const Registry &)            = delete;
    Registry &operator=(const Registry &) = delete;

    // A later registration with the same name replaces the earlier one.
    void add(const fbmdr_reporter_vtable *vt, const std::string &origin);
    const fbmdr_reporter_vtable *find(const std::string &name) const;

    // dlopen/LoadLibrary the plugin and register its reporters. Loading the
    // same path twice is a no-op. Throws Error.
    void load_plugin(const std::string &path);
    // Load every shared library in dir (non-recursive).
    void load_dir(const std::string &dir);

    size_t             size() const { return entries_.size(); }
    const std::string &name(size_t i) const { return entries_[i].name; }
    const std::string &origin(size_t i) const { return entries_[i].origin; }

private:
    struct Entry {
        std::string                  name;
        std::string                  origin;
        const fbmdr_reporter_vtable *vt;
    };
    struct Library {
        std::string path;
        void       *handle;
    };
    std::vector<Entry>   entries_;
    std::vector<Library> libs_;
};

} // namespace fbmdr
