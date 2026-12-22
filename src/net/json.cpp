// json: strict JSON recursive-descent parser, schema check and quoting
// SPEC: spec.md#client-wire-protocol-v1
#include "vesta/net/json.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace vesta::net {
namespace {

bool is_cont(uint8_t b) { return (b & 0xC0U) == 0x80U; }

bool is_valid_utf8(std::string_view s) {
  for (size_t i = 0; i < s.size();) {
    const uint8_t b0 = static_cast<uint8_t>(s[i]);
    if (b0 <= 0x7FU) {
      ++i;
    } else if (b0 >= 0xC2U && b0 <= 0xDFU) {
      if (i + 1 >= s.size() || !is_cont(static_cast<uint8_t>(s[i + 1]))) return false;
      i += 2;
    } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
      if (i + 2 >= s.size()) return false;
      const uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
      const uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
      if (!is_cont(b1) || !is_cont(b2)) return false;
      if ((b0 == 0xE0U && b1 < 0xA0U) || (b0 == 0xEDU && b1 >= 0xA0U)) return false;
      i += 3;
    } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
      if (i + 3 >= s.size()) return false;
      const uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
      const uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
      const uint8_t b3 = static_cast<uint8_t>(s[i + 3]);
      if (!is_cont(b1) || !is_cont(b2) || !is_cont(b3)) return false;
      if ((b0 == 0xF0U && b1 < 0x90U) || (b0 == 0xF4U && b1 > 0x8FU)) return false;
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

void append_utf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7FU) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFU) {
    out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp <= 0xFFFFU) {
    out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  }
}

int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

class Parser {
 public:
  Parser(std::string_view text, const JsonLimits& limits) : text_(text), limits_(limits) {}

  Result<JsonValue> parse_root() {
    skip_ws();
    auto val = parse_value(0);
    if (!val.has_value()) return val;
    skip_ws();
    if (pos_ != text_.size()) {
      return make_error(Code::kInvalidArgument, "trailing bytes after json value");
    }
    return val;
  }

 private:
  void skip_ws() {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
      ++pos_;
    }
  }

  Result<JsonValue> parse_value(uint32_t depth) {
    skip_ws();
    if (pos_ >= text_.size()) return make_error(Code::kInvalidArgument, "unexpected end of json");
    const char c = text_[pos_];
    if (c == '{') return parse_object(depth + 1);
    if (c == '[') return parse_array(depth + 1);
    if (c == '"') {
      auto s = parse_string();
      if (!s.has_value()) return std::unexpected(s.error());
      return JsonValue::make_string(std::move(*s));
    }
    if (c == 't') return parse_literal("true", JsonValue::make_bool(true));
    if (c == 'f') return parse_literal("false", JsonValue::make_bool(false));
    if (c == 'n') return parse_literal("null", JsonValue::make_null());
    if (c == '-' || (c >= '0' && c <= '9')) return parse_int();
    return make_error(Code::kInvalidArgument, "unexpected json token");
  }

  Result<JsonValue> parse_literal(std::string_view lit, JsonValue val) {
    if (text_.substr(pos_, lit.size()) != lit) {
      return make_error(Code::kInvalidArgument, "invalid json literal");
    }
    pos_ += lit.size();
    return val;
  }

  Result<JsonValue> parse_object(uint32_t depth) {
    if (depth > limits_.max_depth) return make_error(Code::kLimitExceeded, "json depth exceeded");
    ++pos_;
    skip_ws();
    std::vector<std::string> keys;
    std::vector<JsonValue> vals;
    std::unordered_set<std::string> seen;
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return JsonValue::make_object(std::move(keys), std::move(vals));
    }
    while (true) {
      skip_ws();
      if (pos_ >= text_.size() || text_[pos_] != '"') {
        return make_error(Code::kInvalidArgument, "expected object key");
      }
      auto key = parse_string();
      if (!key.has_value()) return std::unexpected(key.error());
      if (!seen.insert(*key).second) {
        return make_error(Code::kInvalidArgument, "duplicate object key");
      }
      skip_ws();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return make_error(Code::kInvalidArgument, "expected colon");
      }
      ++pos_;
      auto val = parse_value(depth);
      if (!val.has_value()) return std::unexpected(val.error());
      keys.push_back(std::move(*key));
      vals.push_back(std::move(*val));
      skip_ws();
      if (pos_ >= text_.size()) return make_error(Code::kInvalidArgument, "unterminated object");
      if (text_[pos_] == '}') {
        ++pos_;
        return JsonValue::make_object(std::move(keys), std::move(vals));
      }
      if (text_[pos_] != ',') {
        return make_error(Code::kInvalidArgument, "expected comma or closing brace");
      }
      ++pos_;
    }
  }

  Result<JsonValue> parse_array(uint32_t depth) {
    if (depth > limits_.max_depth) return make_error(Code::kLimitExceeded, "json depth exceeded");
    ++pos_;
    skip_ws();
    std::vector<JsonValue> items;
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return JsonValue::make_array(std::move(items));
    }
    while (true) {
      auto item = parse_value(depth);
      if (!item.has_value()) return std::unexpected(item.error());
      items.push_back(std::move(*item));
      skip_ws();
      if (pos_ >= text_.size()) return make_error(Code::kInvalidArgument, "unterminated array");
      if (text_[pos_] == ']') {
        ++pos_;
        return JsonValue::make_array(std::move(items));
      }
      if (text_[pos_] != ',') {
        return make_error(Code::kInvalidArgument, "expected comma or closing bracket");
      }
      ++pos_;
    }
  }

  Result<uint16_t> parse_hex4() {
    if (pos_ + 4 > text_.size()) {
      return make_error(Code::kInvalidArgument, "truncated unicode escape");
    }
    uint16_t v = 0;
    for (size_t i = 0; i < 4; ++i) {
      const int d = hex_val(text_[pos_ + i]);
      if (d < 0) return make_error(Code::kInvalidArgument, "invalid hex digit in unicode escape");
      v = static_cast<uint16_t>((v << 4U) | static_cast<uint16_t>(d));
    }
    pos_ += 4;
    return v;
  }

  Status parse_unicode_escape(std::string& out) {
    auto first = parse_hex4();
    if (!first.has_value()) return first.error();
    uint32_t cp = *first;
    if (cp >= 0xDC00U && cp <= 0xDFFFU) {
      return make_status(Code::kInvalidArgument, "unpaired low surrogate");
    }
    if (cp >= 0xD800U && cp <= 0xDBFFU) {
      if (pos_ + 2 > text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
        return make_status(Code::kInvalidArgument, "unpaired high surrogate");
      }
      pos_ += 2;
      auto second = parse_hex4();
      if (!second.has_value()) return second.error();
      if (*second < 0xDC00U || *second > 0xDFFFU) {
        return make_status(Code::kInvalidArgument, "invalid surrogate pair");
      }
      cp = 0x10000U + ((cp - 0xD800U) << 10U) + (static_cast<uint32_t>(*second) - 0xDC00U);
    }
    append_utf8(out, cp);
    return Status{};
  }

  Status parse_escape(std::string& out) {
    if (pos_ >= text_.size()) return make_status(Code::kInvalidArgument, "unterminated escape");
    const char e = text_[pos_++];
    if (e == '"' || e == '\\' || e == '/') {
      out.push_back(e);
    } else if (e == 'b') {
      out.push_back('\b');
    } else if (e == 'f') {
      out.push_back('\f');
    } else if (e == 'n') {
      out.push_back('\n');
    } else if (e == 'r') {
      out.push_back('\r');
    } else if (e == 't') {
      out.push_back('\t');
    } else if (e == 'u') {
      return parse_unicode_escape(out);
    } else {
      return make_status(Code::kInvalidArgument, "invalid escape sequence");
    }
    return Status{};
  }

  Result<std::string> parse_string() {
    ++pos_;
    std::string out;
    while (pos_ < text_.size()) {
      const char c = text_[pos_++];
      if (c == '"') return out;
      if (static_cast<unsigned char>(c) < 0x20U) {
        return make_error(Code::kInvalidArgument, "unescaped control character");
      }
      if (c == '\\') {
        const Status st = parse_escape(out);
        if (!st.ok()) return std::unexpected(st);
      } else {
        out.push_back(c);
      }
      if (out.size() > limits_.max_string_bytes) {
        return make_error(Code::kLimitExceeded, "json string exceeds max_string_bytes");
      }
    }
    return make_error(Code::kInvalidArgument, "unterminated string");
  }

  Result<JsonValue> parse_int() {
    bool neg = false;
    if (text_[pos_] == '-') {
      neg = true;
      ++pos_;
      if (pos_ >= text_.size()) return make_error(Code::kInvalidArgument, "invalid integer");
    }
    constexpr uint64_t kMaxPos = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
    constexpr uint64_t kMaxNeg = kMaxPos + 1U;
    uint64_t mag = 0;
    if (text_[pos_] == '0') {
      ++pos_;
      if (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        return make_error(Code::kInvalidArgument, "leading zero in integer");
      }
    } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
      const uint64_t cap = neg ? kMaxNeg : kMaxPos;
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        const uint64_t d = static_cast<uint64_t>(text_[pos_] - '0');
        if (mag > (cap - d) / 10U)
          return make_error(Code::kInvalidArgument, "integer out of range");
        mag = mag * 10U + d;
        ++pos_;
      }
    } else {
      return make_error(Code::kInvalidArgument, "invalid integer");
    }
    if (pos_ < text_.size() && (text_[pos_] == '.' || text_[pos_] == 'e' || text_[pos_] == 'E')) {
      return make_error(Code::kInvalidArgument, "floats are not permitted");
    }
    if (neg) {
      return JsonValue::make_int(mag == kMaxNeg ? std::numeric_limits<int64_t>::min()
                                                : -static_cast<int64_t>(mag));
    }
    return JsonValue::make_int(static_cast<int64_t>(mag));
  }

  std::string_view text_;
  JsonLimits limits_;
  size_t pos_ = 0;
};

}  // namespace

const JsonValue* JsonValue::get(std::string_view name) const {
  if (kind_ != Kind::kObject) return nullptr;
  for (size_t i = 0; i < keys_.size(); ++i) {
    if (keys_[i] == name) return &vals_[i];
  }
  return nullptr;
}

Result<uint64_t> JsonValue::as_u64_string() const {
  if (kind_ != Kind::kString) return make_error(Code::kInvalidArgument, "expected u64 string");
  if (str_.empty() || str_.size() > 20) return make_error(Code::kInvalidArgument, "invalid u64");
  if (str_ == "0") return uint64_t{0};
  if (str_[0] < '1' || str_[0] > '9') return make_error(Code::kInvalidArgument, "invalid u64");
  uint64_t val = 0;
  for (char c : str_) {
    if (c < '0' || c > '9') return make_error(Code::kInvalidArgument, "invalid u64");
    const uint64_t d = static_cast<uint64_t>(c - '0');
    if (val > (std::numeric_limits<uint64_t>::max() - d) / 10U) {
      return make_error(Code::kInvalidArgument, "u64 string overflow");
    }
    val = val * 10U + d;
  }
  return val;
}

Result<std::vector<std::byte>> JsonValue::as_bytes() const {
  if (kind_ != Kind::kString) return make_error(Code::kInvalidArgument, "expected base64 string");
  return base64_decode(str_);
}

std::vector<std::pair<std::string_view, const JsonValue*>> JsonValue::fields() const {
  std::vector<std::pair<std::string_view, const JsonValue*>> out;
  if (kind_ != Kind::kObject) return out;
  out.reserve(keys_.size());
  for (size_t i = 0; i < keys_.size(); ++i) out.emplace_back(keys_[i], &vals_[i]);
  return out;
}

Result<JsonValue> parse_strict(std::string_view text, const JsonLimits& limits) {
  if (text.size() > limits.max_total_bytes) {
    return make_error(Code::kLimitExceeded, "json exceeds max_total_bytes");
  }
  if (!is_valid_utf8(text)) return make_error(Code::kInvalidArgument, "invalid utf-8 in json");
  Parser parser(text, limits);
  return parser.parse_root();
}

Status check_fields(const JsonValue& object, std::span<const FieldSpec> schema) {
  if (object.kind() != JsonValue::Kind::kObject) {
    return make_status(Code::kInvalidArgument, "expected json object");
  }
  for (const auto& [name, val] : object.fields()) {
    const FieldSpec* matched = nullptr;
    for (const FieldSpec& spec : schema) {
      if (spec.name == name) {
        matched = &spec;
        break;
      }
    }
    if (matched == nullptr) return make_status(Code::kInvalidArgument, "unknown field");
    if (val->kind() != matched->kind) {
      return make_status(Code::kInvalidArgument, "field type mismatch");
    }
  }
  for (const FieldSpec& spec : schema) {
    if (spec.required && object.get(spec.name) == nullptr) {
      return make_status(Code::kInvalidArgument, "missing required field");
    }
  }
  return Status{};
}

std::string json_quote(std::string_view text) {
  constexpr std::string_view kHex = "0123456789abcdef";
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('"');
  for (char c : text) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (c == '"') {
      out += "\\\"";
    } else if (c == '\\') {
      out += "\\\\";
    } else if (c == '\b') {
      out += "\\b";
    } else if (c == '\f') {
      out += "\\f";
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else if (u < 0x20U) {
      out += "\\u00";
      out.push_back(kHex[(u >> 4U) & 0x0FU]);
      out.push_back(kHex[u & 0x0FU]);
    } else {
      out.push_back(c);
    }
  }
  out.push_back('"');
  return out;
}

}  // namespace vesta::net
