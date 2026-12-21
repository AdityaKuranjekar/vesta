// limits: data-model caps shared by apply, the engine and the gateway
#pragma once

#include <cstdint>

namespace vesta::session {

struct Limits {
  uint32_t max_id_bytes = 128;
  uint32_t max_key_bytes = 256;
  uint32_t max_patches = 64;
  uint32_t max_checkpoints = 32;
  uint64_t max_item_bytes = 1ULL << 20;
  uint64_t max_session_bytes = 16ULL << 20;
  uint64_t max_get_bytes = 8ULL << 20;
  uint32_t blob_chunk_bytes = 256U << 10;
  uint32_t max_record_bytes = 4U << 20;
  uint64_t blob_inline_threshold = 16ULL << 10;
};

}  // namespace vesta::session
