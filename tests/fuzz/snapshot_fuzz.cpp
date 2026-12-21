// snapshot_fuzz: libFuzzer target for snapshot envelope decoding and body JSON parsing
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "vesta/common/status.h"
#include "vesta/net/json.h"

namespace vesta::storage {
Result<std::string_view> decode_snapshot_envelope(std::span<const std::byte> data);
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const std::byte> bytes = std::as_bytes(std::span<const uint8_t>(data, size));
  const auto envelope = vesta::storage::decode_snapshot_envelope(bytes);
  if (envelope.has_value()) {
    const auto body = vesta::net::parse_strict(*envelope, {});
    (void)body.has_value();
  }
  return 0;
}
