// model: session data model and the single pure transition function
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "vesta/common/status.h"
#include "vesta/session/limits.h"

namespace vesta::session {

inline constexpr size_t kDigestBytes = 32;
inline constexpr size_t kOpIdBytes = 16;

enum class Lifecycle : uint8_t { kIdle, kRunning, kWaitingTool, kComplete };

struct BlobRef {
  std::array<std::byte, kDigestBytes> sha256{};
  uint64_t length = 0;
};

struct Item {
  std::variant<std::string, BlobRef> v;
};

struct Version {
  uint64_t version = 0;
  std::map<std::string, std::vector<Item>> state;
  Lifecycle lifecycle = Lifecycle::kIdle;
  std::optional<int64_t> expected_resume_at_ms;
  int64_t updated_at_ms = 0;
};

struct Patch {
  enum class Kind : uint8_t { kSet, kAppend, kDeleteKey };
  Kind kind = Kind::kSet;
  std::string key;
  std::optional<Item> value;
};

struct CheckpointAction {
  enum class Kind : uint8_t { kBind, kDrop };
  Kind kind = Kind::kBind;
  std::string name;
};

struct Mutation {
  enum class Kind : uint8_t { kCreate, kCommit, kSetLifecycle, kDelete };
  Kind kind = Kind::kCreate;
  std::string tenant;
  std::string session;
  uint64_t expected_version = 0;
  std::array<std::byte, kOpIdBytes> op_id{};
  std::vector<Patch> patches;
  std::optional<CheckpointAction> checkpoint;
  std::optional<Lifecycle> lifecycle;
  std::optional<int64_t> expected_resume_at_ms;
  std::array<std::byte, kDigestBytes> request_fingerprint{};
};

struct MutationResult {
  uint64_t version = 0;
  uint64_t wal_seq = 0;
};

struct SessionState {
  std::deque<std::shared_ptr<const Version>> versions;
  std::map<std::string, uint64_t> checkpoints;
};

[[nodiscard]] Result<SessionState> apply(const std::optional<SessionState>& current,
                                         bool tombstoned, const Mutation& mutation, int64_t now_ms,
                                         const Limits& limits);

[[nodiscard]] SessionState prune(SessionState state, uint32_t keep_last);

[[nodiscard]] std::string encode_wal_payload(const Mutation& mutation, const MutationResult& result,
                                             int64_t now_ms);

struct WalEntry {
  Mutation m;
  MutationResult r;
  int64_t now_ms = 0;
};

[[nodiscard]] Result<WalEntry> decode_wal_payload(std::string_view payload);

[[nodiscard]] std::string_view lifecycle_name(Lifecycle value);
[[nodiscard]] Result<Lifecycle> parse_lifecycle(std::string_view name);

}  // namespace vesta::session
