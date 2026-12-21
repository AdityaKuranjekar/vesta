// wal_crc: CRC32C Castagnoli checksum over byte spans
// SPEC: spec.md#wal-format-v1
#include <bit>
#include <cstdint>

#include "crc32c/crc32c.h"
#include "vesta/wal/format.h"

namespace vesta::wal {

uint32_t crc32c(std::span<const std::byte> data) {
  if (data.empty()) {
    static constexpr uint8_t kEmpty = 0;
    return ::crc32c::Crc32c(&kEmpty, 0);
  }
  const auto* ptr = std::bit_cast<const uint8_t*>(data.data());
  return ::crc32c::Crc32c(ptr, data.size());
}

}  // namespace vesta::wal
