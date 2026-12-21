// json_fuzz: libFuzzer target for strict JSON and base64/u64 value parsing
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "vesta/net/json.h"

namespace {

void walk_value(const vesta::net::JsonValue& val) {
  switch (val.kind()) {
    case vesta::net::JsonValue::Kind::kString: {
      const auto u64_res = val.as_u64_string();
      (void)u64_res.has_value();
      const auto bytes_res = val.as_bytes();
      (void)bytes_res.has_value();
      const auto quoted = vesta::net::json_quote(val.as_string());
      (void)quoted.size();
      break;
    }
    case vesta::net::JsonValue::Kind::kArray: {
      for (const auto& elem : val.as_array()) {
        walk_value(elem);
      }
      break;
    }
    case vesta::net::JsonValue::Kind::kObject: {
      for (const auto& [key, child] : val.fields()) {
        (void)val.get(key);
        if (child != nullptr) {
          walk_value(*child);
        }
      }
      break;
    }
    case vesta::net::JsonValue::Kind::kNull:
    case vesta::net::JsonValue::Kind::kBool:
    case vesta::net::JsonValue::Kind::kInt:
      break;
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  std::string text(size, '\0');
  for (size_t i = 0; i < size; ++i) {
    text[i] = static_cast<char>(data[i]);
  }
  const vesta::net::JsonLimits limits{};
  const auto parsed = vesta::net::parse_strict(text, limits);
  if (parsed.has_value()) {
    walk_value(*parsed);
  }
  return 0;
}
