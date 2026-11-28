// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// A small JSON DOM. Used only for configuration and reporter options, never
// for the data path (that uses the streaming mapper).
#pragma once

#include "core/common.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fbmdr {

class Value {
public:
    enum Kind { Null, Bool, Number, String, Array, Object };

    Value() = default;
    static Value make_bool(bool b) { Value v; v.kind_ = Bool; v.b_ = b; return v; }
    static Value make_number(double d, bool is_int, int64_t i) { Value v; v.kind_ = Number; v.d_ = d; v.is_int_ = is_int; v.i_ = i; return v; }
    static Value make_string(std::string s) { Value v; v.kind_ = String; v.s_ = std::move(s); return v; }
    static Value make_array() { Value v; v.kind_ = Array; return v; }
    static Value make_object() { Value v; v.kind_ = Object; return v; }

    Kind kind() const { return kind_; }
    bool is_null() const { return kind_ == Null; }
    bool is_bool() const { return kind_ == Bool; }
    bool is_number() const { return kind_ == Number; }
    bool is_string() const { return kind_ == String; }
    bool is_array() const { return kind_ == Array; }
    bool is_object() const { return kind_ == Object; }
    bool is_int() const { return kind_ == Number && is_int_; }

    bool               as_bool() const { return b_; }
    double             as_double() const { return d_; }
    int64_t            as_int() const { return is_int_ ? i_ : (int64_t)d_; }
    const std::string &as_string() const { return s_; }
    std::string       &as_string() { return s_; }

    // Arrays
    const std::vector<Value> &items() const { return arr_; }
    std::vector<Value>       &items() { return arr_; }
    // Objects (insertion ordered)
    const std::vector<std::pair<std::string, Value>> &members() const { return obj_; }
    std::vector<std::pair<std::string, Value>>       &members() { return obj_; }

    const Value *get(const std::string &key) const;
    // Dotted lookup: "retry.max", "headers.Authorization".
    const Value *find_path(const char *dotted) const;
    void         set(const std::string &key, Value v);

    std::string get_string(const std::string &key, const std::string &def = "") const;
    int64_t     get_int(const std::string &key, int64_t def) const;
    double      get_double(const std::string &key, double def) const;
    bool        get_bool(const std::string &key, bool def) const;

    std::string dump() const;

private:
    void dump_to(std::string &out) const;

    Kind                                       kind_   = Null;
    bool                                       b_      = false;
    bool                                       is_int_ = false;
    double                                     d_      = 0;
    int64_t                                    i_      = 0;
    std::string                                s_;
    std::vector<Value>                         arr_;
    std::vector<std::pair<std::string, Value>> obj_;
};

// Parse JSON text. Throws Error(FBMDR_ERR_CONFIG) with line/column on error.
Value parse_json(const char *data, size_t len, const char *what = "config");

// Append s as a quoted, escaped JSON string.
void json_quote(std::string &out, const char *s, size_t n);

} // namespace fbmdr
