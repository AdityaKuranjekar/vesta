// wal_crc: stub until T052
#include "vesta/wal/format.h"

namespace vesta::wal {

uint32_t crc32c(std::span<const std::byte>) { unimplemented("crc32c"); }

}  // namespace vesta::wal
