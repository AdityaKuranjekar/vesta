// limits: data-model caps shared by apply, the engine and the gateway
#pragma once

#include <cstdint>

namespace vesta::session {

inline constexpr uint32_t kDefaultLimitMaxIdBytes = 128;
inline constexpr uint32_t kDefaultLimitMaxKeyBytes = 256;
inline constexpr uint32_t kDefaultLimitMaxPatches = 64;
inline constexpr uint32_t kDefaultLimitMaxCheckpoints = 32;
inline constexpr uint64_t kDefaultLimitMaxItemBytes = 1ULL << 20;
inline constexpr uint64_t kDefaultLimitMaxSessionBytes = 16ULL << 20;
inline constexpr uint64_t kDefaultLimitMaxGetBytes = 8ULL << 20;
inline constexpr uint32_t kDefaultLimitBlobChunkBytes = 256U << 10;
inline constexpr uint32_t kDefaultLimitMaxRecordBytes = 4U << 20;
inline constexpr uint64_t kDefaultLimitBlobInlineThreshold = 16ULL << 10;

struct Limits {
  uint32_t max_id_bytes = kDefaultLimitMaxIdBytes;
  uint32_t max_key_bytes = kDefaultLimitMaxKeyBytes;
  uint32_t max_patches = kDefaultLimitMaxPatches;
  uint32_t max_checkpoints = kDefaultLimitMaxCheckpoints;
  uint64_t max_item_bytes = kDefaultLimitMaxItemBytes;
  uint64_t max_session_bytes = kDefaultLimitMaxSessionBytes;
  uint64_t max_get_bytes = kDefaultLimitMaxGetBytes;
  uint32_t blob_chunk_bytes = kDefaultLimitBlobChunkBytes;
  uint32_t max_record_bytes = kDefaultLimitMaxRecordBytes;
  uint64_t blob_inline_threshold = kDefaultLimitBlobInlineThreshold;
};

}  // namespace vesta::session
