// engine: durable group-commit storage engine
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "vesta/common/clock.h"
#include "vesta/common/status.h"
#include "vesta/fs/fs.h"
#include "vesta/session/limits.h"
#include "vesta/session/model.h"
#include "vesta/storage/root.h"

namespace vesta::metrics {
class Registry;
}

namespace vesta::storage {

struct TestHooks {
  std::function<void()> after_append;
  std::function<void()> after_sync;
  std::function<void()> after_publish;
  std::function<void()> before_reply;
};

inline constexpr uint32_t kDefaultEngineBatchMaxRecords = 64;
inline constexpr uint32_t kDefaultEngineBatchMaxUs = 1000;
inline constexpr uint32_t kDefaultEngineK = 8;
inline constexpr uint64_t kDefaultEngineRetryHorizonR = 100000;
inline constexpr uint64_t kDefaultEngineSegmentMaxBytes = 64ULL << 20;
inline constexpr uint64_t kDefaultEngineBlobInlineThreshold = 16ULL << 10;
inline constexpr uint64_t kDefaultEngineQueueMaxItems = 4096;
inline constexpr uint64_t kDefaultEngineQueueMaxBytes = 64ULL << 20;
inline constexpr uint64_t kDefaultEngineBlobGraceMs = 60000;

struct Options {
  std::string dir;
  uint32_t batch_max_records = kDefaultEngineBatchMaxRecords;
  uint32_t batch_max_us = kDefaultEngineBatchMaxUs;
  uint32_t K = kDefaultEngineK;
  uint64_t retry_horizon_R = kDefaultEngineRetryHorizonR;
  uint64_t segment_max_bytes = kDefaultEngineSegmentMaxBytes;
  uint64_t blob_inline_threshold = kDefaultEngineBlobInlineThreshold;
  uint64_t queue_max_items = kDefaultEngineQueueMaxItems;
  uint64_t queue_max_bytes = kDefaultEngineQueueMaxBytes;
  uint64_t blob_grace_ms = kDefaultEngineBlobGraceMs;
  session::Limits limits;
  Clock* clock = nullptr;
  bool manual_writer = false;
  metrics::Registry* metrics = nullptr;
  TestHooks hooks;
};

struct Stats {
  uint64_t sessions = 0;
  uint64_t live_versions = 0;
  uint64_t commits = 0;
  uint64_t conflicts = 0;
  uint64_t retry_hits = 0;
  uint64_t wal_bytes = 0;
  uint64_t blobs = 0;
  uint64_t blob_bytes = 0;
};

[[nodiscard]] Status validate_options(const Options& options);

using Completion = std::function<void(Result<session::MutationResult>)>;

class Engine {
 public:
  [[nodiscard]] static Result<std::unique_ptr<Engine>> open(fs::Fs& filesystem, Options options);
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;
  Engine(Engine&&) = delete;
  Engine& operator=(Engine&&) = delete;

  void submit(session::Mutation mutation, Completion done);
  [[nodiscard]] bool step_batch();

  [[nodiscard]] Result<session::Version> get(const std::string& tenant, const std::string& session,
                                             std::optional<uint64_t> version,
                                             std::optional<std::string> checkpoint);
  [[nodiscard]] Result<std::string> get_blob(const std::string& tenant, const std::string& session,
                                             uint64_t version, const std::string& key,
                                             uint32_t item, uint64_t off, uint64_t len);
  [[nodiscard]] Result<std::string> read_blob_for_cache(
      const std::string& tenant, const std::array<std::byte, session::kDigestBytes>& digest,
      uint64_t length);
  [[nodiscard]] Status snapshot_now();
  [[nodiscard]] bool write_path_open() const;
  [[nodiscard]] Stats stats(const std::string& tenant) const;
  [[nodiscard]] std::shared_ptr<const Root> root() const;
  void shutdown();

 private:
  struct Impl;
  explicit Engine(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace vesta::storage
