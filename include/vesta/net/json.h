// json: strict JSON value, parser and base64
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vesta/common/status.h"

namespace vesta::net {

struct JsonLimits {
  uint32_t max_depth = 16;
  uint32_t max_string_bytes = 8U << 20;
  uint32_t max_total_bytes = 16U << 20;
};

class JsonValue {
 public:
  enum class Kind : uint8_t { kNull, kBool, kInt, kString, kArray, kObject };

  JsonValue() = default;

  [[nodiscard]] Kind kind() const { return kind_; }
  [[nodiscard]] const JsonValue* get(std::string_view name) const;
  [[nodiscard]] const std::string& as_string() const { return str_; }
  [[nodiscard]] Result<uint64_t> as_u64_string() const;
  [[nodiscard]] Result<std::vector<std::byte>> as_bytes() const;
  [[nodiscard]] const std::vector<JsonValue>& as_array() const { return vals_; }
  [[nodiscard]] std::vector<std::pair<std::string_view, const JsonValue*>> fields() const;
  [[nodiscard]] bool as_bool() const { return bool_; }
  [[nodiscard]] int64_t as_int() const { return int_; }

  static JsonValue make_null() { return JsonValue(); }
  static JsonValue make_bool(bool b) {
    JsonValue v;
    v.kind_ = Kind::kBool;
    v.bool_ = b;
    return v;
  }
  static JsonValue make_int(int64_t i) {
    JsonValue v;
    v.kind_ = Kind::kInt;
    v.int_ = i;
    return v;
  }
  static JsonValue make_string(std::string s) {
    JsonValue v;
    v.kind_ = Kind::kString;
    v.str_ = std::move(s);
    return v;
  }
  static JsonValue make_array(std::vector<JsonValue> items) {
    JsonValue v;
    v.kind_ = Kind::kArray;
    v.vals_ = std::move(items);
    return v;
  }
  static JsonValue make_object(std::vector<std::string> names, std::vector<JsonValue> values) {
    JsonValue v;
    v.kind_ = Kind::kObject;
    v.keys_ = std::move(names);
    v.vals_ = std::move(values);
    return v;
  }

 private:
  Kind kind_ = Kind::kNull;
  bool bool_ = false;
  int64_t int_ = 0;
  std::string str_;
  std::vector<std::string> keys_;
  std::vector<JsonValue> vals_;
};

struct FieldSpec {
  std::string_view name;
  JsonValue::Kind kind;
  bool required;
};

[[nodiscard]] Result<JsonValue> parse_strict(std::string_view text, const JsonLimits& limits);
[[nodiscard]] Status check_fields(const JsonValue& object, std::span<const FieldSpec> schema);

[[nodiscard]] std::string base64_encode(std::span<const std::byte> data);
[[nodiscard]] Result<std::vector<std::byte>> base64_decode(std::string_view text);
[[nodiscard]] std::string json_quote(std::string_view text);

}  // namespace vesta::net
