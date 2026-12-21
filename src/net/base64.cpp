// base64: stub until T053
#include "vesta/net/json.h"

namespace vesta::net {

std::string base64_encode(std::span<const std::byte>) { unimplemented("base64_encode"); }
Result<std::vector<std::byte>> base64_decode(std::string_view) { unimplemented("base64_decode"); }

}  // namespace vesta::net
