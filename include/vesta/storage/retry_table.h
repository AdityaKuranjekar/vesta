// retry_table: idempotency index keyed by tenant and operation id
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "vesta/common/status.h"
#include "vesta/session/model.h"

namespace vesta::storage {

inline constexpr size_t kRetryOpIdBytes = 16;
inline constexpr size_t kRetryFingerprintBytes = 32;

enum class Hit : uint8_t { kMiss, kSame, kReused };

using OpId = std::array<std::byte, kRetryOpIdBytes>;
using Fingerprint = std::array<std::byte, kRetryFingerprintBytes>;

class RetryTable {
 public:
  RetryTable();
  RetryTable(const RetryTable& other);
  RetryTable& operator=(const RetryTable& other);
  RetryTable(RetryTable&& other) noexcept;
  RetryTable& operator=(RetryTable&& other) noexcept;
  ~RetryTable();

  [[nodiscard]] std::pair<Hit, std::optional<session::MutationResult>> lookup(
      const std::string& tenant, const OpId& op_id, const Fingerprint& fingerprint) const;
  void insert(const std::string& tenant, const OpId& op_id, const Fingerprint& fingerprint,
              const session::MutationResult& result, uint64_t seq);
  void join_pending(const OpId& op_id,
                    std::function<void(Result<session::MutationResult>)> callback);
  void expire_through(uint64_t seq);
  [[nodiscard]] size_t size() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace vesta::storage
