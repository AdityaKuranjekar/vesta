// recovery: startup validation, snapshot load, WAL replay and tail repair
// SPEC: spec.md#snapshot-and-recovery
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "vesta/fs/fs.h"
#include "vesta/session/limits.h"
#include "vesta/storage/manifest.h"
#include "vesta/storage/retry_table.h"
#include "vesta/storage/root.h"
#include "vesta/wal/format.h"

namespace vesta::storage {

struct RecoveryOptions {
  ManifestSettings settings;
  session::Limits limits;
};

struct RecoveredStore {
  Manifest manifest;
  std::shared_ptr<const Root> root;
  std::vector<Key> tombstones;
  std::vector<std::tuple<std::string, OpId, Fingerprint, session::MutationResult>> retries;
  uint64_t snapshot_cut = 0;
  wal::SegmentHeader active_header;
  std::string active_path;
  uint64_t active_end = 0;
  uint64_t next_seq = 1;
  bool repaired_tail = false;
};

[[nodiscard]] Result<RecoveredStore> recover_store(fs::Fs& filesystem, const std::string& dir,
                                                   const RecoveryOptions& options);

}
