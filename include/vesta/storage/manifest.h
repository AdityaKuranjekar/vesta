// manifest: durable store identity and replay-affecting settings
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "vesta/fs/fs.h"

namespace vesta::storage {

inline constexpr uint32_t kDefaultStoreKeepVersions = 8;
inline constexpr uint64_t kDefaultStoreRetryHorizon = 100000;
inline constexpr uint64_t kDefaultStoreSegmentMaxBytes = 64ULL << 20;
inline constexpr uint32_t kDefaultStoreMaxRecordBytes = 4U << 20;
inline constexpr uint64_t kDefaultStoreBlobInlineThreshold = 16ULL << 10;

struct ManifestSettings {
  uint32_t keep_versions = kDefaultStoreKeepVersions;
  uint64_t retry_horizon = kDefaultStoreRetryHorizon;
  uint64_t segment_max_bytes = kDefaultStoreSegmentMaxBytes;
  uint32_t max_record_bytes = kDefaultStoreMaxRecordBytes;
  uint64_t blob_inline_threshold = kDefaultStoreBlobInlineThreshold;
};

struct Manifest {
  std::array<std::byte, fs::kUuidBytes> uuid{};
  uint64_t epoch = 1;
  uint64_t generation = 1;
  ManifestSettings settings;
  std::vector<std::string> tenant_dirs;

  [[nodiscard]] static Result<Manifest> load(fs::Fs& filesystem, const std::string& dir);
  [[nodiscard]] static Status publish(fs::Fs& filesystem, const std::string& dir,
                                      const Manifest& manifest);
};

[[nodiscard]] Status format_store(fs::Fs& filesystem, const std::string& dir,
                                  std::array<std::byte, fs::kUuidBytes> uuid);
[[nodiscard]] Status format_store(fs::Fs& filesystem, const std::string& dir,
                                  std::array<std::byte, fs::kUuidBytes> uuid,
                                  const ManifestSettings& settings);

}  // namespace vesta::storage
