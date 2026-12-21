// json: stub until T053
#include "vesta/net/json.h"

namespace vesta::net {

const JsonValue* JsonValue::get(std::string_view) const { unimplemented("JsonValue::get"); }
Result<uint64_t> JsonValue::as_u64_string() const { unimplemented("JsonValue::as_u64_string"); }
Result<std::vector<std::byte>> JsonValue::as_bytes() const { unimplemented("JsonValue::as_bytes"); }
std::vector<std::pair<std::string_view, const JsonValue*>> JsonValue::fields() const {
  unimplemented("JsonValue::fields");
}
Result<JsonValue> parse_strict(std::string_view, const JsonLimits&) {
  unimplemented("parse_strict");
}
Status check_fields(const JsonValue&, std::span<const FieldSpec>) { unimplemented("check_fields"); }
std::string json_quote(std::string_view) { unimplemented("json_quote"); }

}  // namespace vesta::net
