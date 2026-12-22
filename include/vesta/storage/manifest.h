// manifest: durable store identity and replay-affecting settings
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "vesta/fs/fs.h"

namespace vesta::storage {

struct ManifestSettings {
  uint32_t keep_versions = 8;
  uint64_t retry_horizon = 100000;
  uint64_t segment_max_bytes = 64ULL << 20;
  uint32_t max_record_bytes = 4U << 20;
  uint64_t blob_inline_threshold = 16ULL << 10;
};

struct Manifest {
  std::array<std::byte, 16> uuid{};
  uint64_t epoch = 1;
  uint64_t generation = 1;
  ManifestSettings settings;
  std::vector<std::string> tenant_dirs;

  [[nodiscard]] static Result<Manifest> load(fs::Fs& fs, const std::string& dir);
  [[nodiscard]] static Status publish(fs::Fs& fs, const std::string& dir, const Manifest& manifest);
};

[[nodiscard]] Status format_store(fs::Fs& fs, const std::string& dir,
                                  std::array<std::byte, 16> uuid);
[[nodiscard]] Status format_store(fs::Fs& fs, const std::string& dir,
                                  std::array<std::byte, 16> uuid, const ManifestSettings& settings);

}  // namespace vesta::storage
