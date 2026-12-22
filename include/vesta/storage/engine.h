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

struct Options {
  std::string dir;
  uint32_t batch_max_records = 64;
  uint32_t batch_max_us = 1000;
  uint32_t K = 8;
  uint64_t retry_horizon_R = 100000;
  uint64_t segment_max_bytes = 64ULL << 20;
  uint64_t blob_inline_threshold = 16ULL << 10;
  uint64_t queue_max_items = 4096;
  uint64_t queue_max_bytes = 64ULL << 20;
  uint64_t blob_grace_ms = 60000;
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
  [[nodiscard]] static Result<std::unique_ptr<Engine>> open(fs::Fs& fs, Options options);
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  void submit(session::Mutation mutation, Completion done);
  [[nodiscard]] bool step_batch();

  [[nodiscard]] Result<session::Version> get(const std::string& tenant, const std::string& session,
                                             std::optional<uint64_t> version,
                                             std::optional<std::string> checkpoint);
  [[nodiscard]] Result<std::string> get_blob(const std::string& tenant, const std::string& session,
                                             uint64_t version, const std::string& key,
                                             uint32_t item, uint64_t off, uint64_t len);
  [[nodiscard]] Result<std::string> read_blob_for_cache(const std::string& tenant,
                                                        const std::array<std::byte, 32>& digest,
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
