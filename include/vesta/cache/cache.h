// cache: tenant-partitioned byte cache with pluggable per-tenant eviction policy
#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "vesta/common/clock.h"
#include "vesta/common/status.h"
#include "vesta/session/model.h"

namespace vesta::cache {

inline constexpr size_t kKeyDigestBytes = 32;
inline constexpr double kRunningRetentionMult = 2.0;
inline constexpr double kWaitingRetentionMult = 4.0;
inline constexpr double kCompleteRetentionMult = 0.05;
inline constexpr double kBonusCapFraction = 0.5;
inline constexpr int64_t kDefaultHintTtlMs = 300000;
inline constexpr uint64_t kDefaultCacheCapacity = 64ULL << 20;

struct Key {
  std::string tenant;
  std::string session;
  uint64_t version = 0;
  std::array<std::byte, kKeyDigestBytes> digest{};
  auto operator<=>(const Key&) const = default;
};

struct Hint {
  session::Lifecycle lifecycle = session::Lifecycle::kIdle;
  std::optional<int64_t> resume_at_ms;
  std::optional<uint64_t> version = std::nullopt;
};

struct CostModel {
  double seek_ms = 0.0;
  double bw_bytes_per_ms = 1.0;
  [[nodiscard]] double cost(uint64_t bytes) const {
    return seek_ms + (static_cast<double>(bytes) / bw_bytes_per_ms);
  }
};

struct RetentionParams {
  double mult_running = kRunningRetentionMult;
  double mult_waiting = kWaitingRetentionMult;
  double mult_idle = 1.0;
  double mult_complete = kCompleteRetentionMult;
  double bonus_cap_frac = kBonusCapFraction;
  int64_t hint_ttl_ms = kDefaultHintTtlMs;
};

struct CacheConfig {
  uint64_t capacity = kDefaultCacheCapacity;
  std::map<std::string, uint64_t> per_tenant_quota;
  uint64_t shared_reserve = 0;
};

struct CacheStats {
  uint64_t reserved = 0;
  uint64_t occupied = 0;
  uint64_t hits = 0;
  uint64_t misses = 0;
  uint64_t evictions = 0;
  uint64_t wasted_prefetch = 0;
};

using Loader = std::function<Result<std::string>(const Key&)>;

class CachePolicy {
 public:
  virtual ~CachePolicy() = default;
  CachePolicy() = default;
  CachePolicy(const CachePolicy&) = default;
  CachePolicy& operator=(const CachePolicy&) = default;
  CachePolicy(CachePolicy&&) = default;
  CachePolicy& operator=(CachePolicy&&) = default;
  virtual void on_insert(const Key& key, uint64_t charged, double cost) = 0;
  virtual void on_hit(const Key& key) = 0;
  virtual void on_hint(const std::string& tenant, const std::string& session, Hint hint,
                       int64_t now) = 0;
  [[nodiscard]] virtual std::optional<Key> victim(const std::string& tenant, int64_t now) = 0;
  virtual void on_erase(const Key& key) = 0;
};

using PolicyFactory = std::function<std::unique_ptr<CachePolicy>()>;

[[nodiscard]] std::unique_ptr<CachePolicy> make_lru();
[[nodiscard]] std::unique_ptr<CachePolicy> make_gdsf();
[[nodiscard]] std::unique_ptr<CachePolicy> make_arc(uint64_t capacity);
[[nodiscard]] std::unique_ptr<CachePolicy> make_retention(RetentionParams params);
[[nodiscard]] std::unique_ptr<CachePolicy> make_prefetch(RetentionParams params);

class Cache {
 public:
  Cache(CacheConfig config, PolicyFactory policy, Loader loader, CostModel cost, Clock& clock);
  ~Cache();
  Cache(const Cache&) = delete;
  Cache& operator=(const Cache&) = delete;
  Cache(Cache&&) = delete;
  Cache& operator=(Cache&&) = delete;

  [[nodiscard]] Result<std::shared_ptr<const std::string>> get(const Key& key);
  [[nodiscard]] Result<std::shared_ptr<const std::string>> get(const Key& key,
                                                               const Loader& loader);
  void hint(const std::string& tenant, const std::string& session, Hint hint);
  [[nodiscard]] CacheStats stats(const std::string& tenant) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

class Prefetcher {
 public:
  Prefetcher(Cache& cache, Clock& clock);
  ~Prefetcher();
  Prefetcher(const Prefetcher&) = delete;
  Prefetcher& operator=(const Prefetcher&) = delete;
  Prefetcher(Prefetcher&&) = delete;
  Prefetcher& operator=(Prefetcher&&) = delete;

  void schedule(const Key& key, int64_t at_ms);
  void cancel(const std::string& tenant, const std::string& session);
  void stop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}
