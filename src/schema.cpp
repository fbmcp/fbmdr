// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "schema.h"

#include "core/numbers.h"

namespace fbmdr {

size_t type_size(fbmdr_type t) {
  switch (t) {
    case FBMDR_TYPE_BOOL:
      return 1;
    case FBMDR_TYPE_INT32:
    case FBMDR_TYPE_FLOAT32:
      return 4;
    case FBMDR_TYPE_INT64:
    case FBMDR_TYPE_FLOAT64:
    case FBMDR_TYPE_TIMESTAMP:
      return 8;
    case FBMDR_TYPE_STRING:
    case FBMDR_TYPE_JSON:
      return sizeof(fbmdr_str);
  }
  return 8;
}

const char* type_name(fbmdr_type t) {
  switch (t) {
    case FBMDR_TYPE_BOOL:
      return "bool";
    case FBMDR_TYPE_INT32:
      return "int32";
    case FBMDR_TYPE_INT64:
      return "int64";
    case FBMDR_TYPE_FLOAT32:
      return "float32";
    case FBMDR_TYPE_FLOAT64:
      return "float64";
    case FBMDR_TYPE_TIMESTAMP:
      return "timestamp";
    case FBMDR_TYPE_STRING:
      return "string";
    case FBMDR_TYPE_JSON:
      return "json";
  }
  return "?";
}

bool type_from_name(const std::string& s, fbmdr_type* out) {
  struct {
    const char* n;
    fbmdr_type t;
  } const names[] = {
      {"bool", FBMDR_TYPE_BOOL},          {"boolean", FBMDR_TYPE_BOOL},
      {"int32", FBMDR_TYPE_INT32},        {"int", FBMDR_TYPE_INT64},
      {"int64", FBMDR_TYPE_INT64},        {"integer", FBMDR_TYPE_INT64},
      {"float32", FBMDR_TYPE_FLOAT32},    {"float", FBMDR_TYPE_FLOAT64},
      {"float64", FBMDR_TYPE_FLOAT64},    {"double", FBMDR_TYPE_FLOAT64},
      {"number", FBMDR_TYPE_FLOAT64},     {"timestamp", FBMDR_TYPE_TIMESTAMP},
      {"datetime", FBMDR_TYPE_TIMESTAMP}, {"string", FBMDR_TYPE_STRING},
      {"text", FBMDR_TYPE_STRING},        {"json", FBMDR_TYPE_JSON},
  };
  for (const auto& n : names)
    if (s == n.n) return *out = n.t, true;
  return false;
}

void Schema::finalize() {
  c_fields.clear();
  for (const auto& f : fields) c_fields.push_back({f.name.c_str(), f.type});
}

namespace {

DefaultValue convert_default(const FieldSpec& f, const Value& v) {
  DefaultValue d;
  d.set = true;
  auto bad = [&] {
    fail(FBMDR_ERR_CONFIG, "field '" + f.name +
                               "': default does not match type " +
                               type_name(f.type));
  };
  switch (f.type) {
    case FBMDR_TYPE_BOOL:
      if (!v.is_bool()) bad();
      d.i = v.as_bool();
      break;
    case FBMDR_TYPE_INT32:
    case FBMDR_TYPE_INT64:
      if (!v.is_number()) bad();
      d.i = v.as_int();
      break;
    case FBMDR_TYPE_FLOAT32:
    case FBMDR_TYPE_FLOAT64:
      if (!v.is_number()) bad();
      d.d = v.as_double();
      break;
    case FBMDR_TYPE_TIMESTAMP:
      if (v.is_number())
        d.i = v.as_int();
      else if (!v.is_string() ||
               !parse_iso8601(v.as_string().data(), v.as_string().size(), &d.i))
        bad();
      break;
    case FBMDR_TYPE_STRING:
      if (v.is_string())
        d.s = v.as_string();
      else
        d.s = v.dump();
      break;
    case FBMDR_TYPE_JSON:
      d.s = v.dump();
      break;
  }
  return d;
}

}  // namespace

Schema parse_schema(const Value& fields) {
  if (!fields.is_array() || fields.items().empty())
    fail(FBMDR_ERR_CONFIG, "input.fields must be a non-empty array");
  Schema s;
  for (const Value& fv : fields.items()) {
    if (!fv.is_object())
      fail(FBMDR_ERR_CONFIG, "each input.fields entry must be an object");
    FieldSpec f;
    f.name = fv.get_string("name");
    if (f.name.empty())
      fail(FBMDR_ERR_CONFIG, "input.fields entry without a name");
    for (const auto& o : s.fields)
      if (o.name == f.name)
        fail(FBMDR_ERR_CONFIG, "duplicate field name '" + f.name + "'");
    std::string tn = fv.get_string("type", "string");
    if (!type_from_name(tn, &f.type))
      fail(FBMDR_ERR_CONFIG,
           "field '" + f.name + "': unknown type '" + tn + "'");
    f.path_text = fv.get_string("path", "$." + f.name);
    f.path = parse_path(f.path_text);
    for (const auto& st : f.path)
      if (st.kind == PathStep::Wildcard)
        fail(FBMDR_ERR_CONFIG,
             "field '" + f.name + "': [*] is only allowed in input.records");
    f.required = fv.get_bool("required", false);
    std::string tf = fv.get_string("format", "auto");
    if (tf == "auto")
      f.ts_format = TsFormat::Auto;
    else if (tf == "iso8601" || tf == "rfc3339")
      f.ts_format = TsFormat::Iso8601;
    else if (tf == "epoch_s" || tf == "unix")
      f.ts_format = TsFormat::EpochS;
    else if (tf == "epoch_ms")
      f.ts_format = TsFormat::EpochMs;
    else if (tf == "epoch_us")
      f.ts_format = TsFormat::EpochUs;
    else if (tf == "epoch_ns")
      f.ts_format = TsFormat::EpochNs;
    else
      fail(FBMDR_ERR_CONFIG,
           "field '" + f.name + "': unknown format '" + tf + "'");
    if (const Value* dv = fv.get("default")) {
      if (!dv->is_null()) f.def = convert_default(f, *dv);
    }
    s.fields.push_back(std::move(f));
  }
  s.finalize();
  return s;
}

}  // namespace fbmdr
