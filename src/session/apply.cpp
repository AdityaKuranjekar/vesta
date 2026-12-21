// apply: pure session transitions and history retention
// SPEC: spec.md#data-model
#include <algorithm>
#include <array>
#include <limits>

#include "vesta/net/json.h"
#include "vesta/session/model.h"

namespace vesta::session {
namespace {

constexpr std::array<std::string_view, 4> kLifecycleNames{"IDLE", "RUNNING", "WAITING_TOOL",
                                                          "COMPLETE"};

Status validate_name(std::string_view name, uint32_t max_bytes) {
  if (name.size() > max_bytes) {
    return make_status(Code::kLimitExceeded, "name exceeds byte limit");
  }
  if (name.empty() || !net::parse_strict(net::json_quote(name), {1, max_bytes, UINT32_MAX})) {
    return make_status(Code::kInvalidArgument, "name must be nonempty UTF-8");
  }
  return {};
}

uint64_t item_size(const Item& item) {
  if (const auto* bytes = std::get_if<std::string>(&item.v)) {
    return bytes->size();
  }
  return std::get<BlobRef>(item.v).length;
}

Status apply_patches(Version& next, const std::vector<Patch>& patches, const Limits& limits) {
  if (patches.size() > limits.max_patches) {
    return make_status(Code::kLimitExceeded, "too many patches");
  }
  for (const auto& patch : patches) {
    if (auto status = validate_name(patch.key, limits.max_key_bytes); !status.ok()) {
      return status;
    }
    switch (patch.kind) {
      case Patch::Kind::kDeleteKey:
        if (patch.value) {
          return make_status(Code::kInvalidArgument, "delete-key cannot carry a value");
        }
        next.state.erase(patch.key);
        continue;
      case Patch::Kind::kSet:
      case Patch::Kind::kAppend:
        break;
      default:
        return make_status(Code::kInvalidArgument, "unknown patch kind");
    }
    if (!patch.value) {
      return make_status(Code::kInvalidArgument, "patch requires a value");
    }
    const uint64_t size = item_size(*patch.value);
    if (size > limits.max_item_bytes || (std::holds_alternative<std::string>(patch.value->v) &&
                                         size > limits.blob_inline_threshold)) {
      return make_status(Code::kLimitExceeded, "item exceeds byte limit");
    }
    auto& items = next.state[patch.key];
    if (patch.kind == Patch::Kind::kSet) {
      items.clear();
    }
    items.push_back(*patch.value);
  }
  uint64_t remaining = limits.max_session_bytes;
  for (const auto& [key, items] : next.state) {
    if (key.size() > remaining) {
      return make_status(Code::kLimitExceeded, "session exceeds byte limit");
    }
    remaining -= key.size();
    for (const Item& item : items) {
      const auto size = item_size(item);
      if (size > remaining) {
        return make_status(Code::kLimitExceeded, "session exceeds byte limit");
      }
      remaining -= size;
    }
  }
  return {};
}

Status apply_checkpoint(SessionState& state, const CheckpointAction& action, uint64_t version,
                        const Limits& limits) {
  if (auto status = validate_name(action.name, limits.max_id_bytes); !status.ok()) {
    return status;
  }
  switch (action.kind) {
    case CheckpointAction::Kind::kBind:
      if (state.checkpoints.contains(action.name)) {
        return make_status(Code::kAlreadyExists, "checkpoint already exists");
      }
      if (state.checkpoints.size() >= limits.max_checkpoints) {
        return make_status(Code::kLimitExceeded, "too many checkpoints");
      }
      state.checkpoints.emplace(action.name, version);
      return {};
    case CheckpointAction::Kind::kDrop:
      if (state.checkpoints.erase(action.name) == 0) {
        return make_status(Code::kNotFound, "checkpoint does not exist");
      }
      return {};
  }
  return make_status(Code::kInvalidArgument, "unknown checkpoint action");
}

}

Result<SessionState> apply(const std::optional<SessionState>& current, bool tombstoned,
                           const Mutation& mutation, int64_t now_ms, const Limits& limits) {
  for (const auto* id : {&mutation.tenant, &mutation.session}) {
    if (auto status = validate_name(*id, limits.max_id_bytes); !status.ok()) {
      return std::unexpected(status);
    }
  }
  const bool live = current && !current->versions.empty();
  const auto head = live ? current->versions.back() : nullptr;
  const bool create = mutation.kind == Mutation::Kind::kCreate;
  if (create && (tombstoned || live)) {
    return make_error(Code::kAlreadyExists, "session ID is already used");
  }
  if (!create && (tombstoned || !live)) {
    return make_error(Code::kNotFound, "no live session");
  }
  const uint64_t version = head ? head->version : 0;
  if (mutation.expected_version != version) {
    return make_error(Code::kVersionConflict, "expected version does not match", version);
  }
  if (version == std::numeric_limits<uint64_t>::max()) {
    return make_error(Code::kLimitExceeded, "version exhausted");
  }

  if ((mutation.kind != Mutation::Kind::kCommit &&
       (!mutation.patches.empty() || mutation.checkpoint)) ||
      (mutation.kind != Mutation::Kind::kSetLifecycle &&
       (mutation.lifecycle || mutation.expected_resume_at_ms))) {
    return make_error(Code::kInvalidArgument, "fields do not match mutation kind");
  }
  if (mutation.kind == Mutation::Kind::kDelete) {
    return SessionState{};
  }
  SessionState result = live ? *current : SessionState{};
  Version next = head ? *head : Version{};
  next.version = version + 1;
  next.updated_at_ms = now_ms;
  switch (mutation.kind) {
    case Mutation::Kind::kCreate:
      break;
    case Mutation::Kind::kCommit:
      if (mutation.patches.empty() && !mutation.checkpoint) {
        return make_error(Code::kInvalidArgument, "commit requires a patch or checkpoint");
      }
      if (auto status = apply_patches(next, mutation.patches, limits); !status.ok()) {
        return std::unexpected(status);
      }
      if (mutation.checkpoint) {
        auto status = apply_checkpoint(result, *mutation.checkpoint, next.version, limits);
        if (!status.ok()) {
          return std::unexpected(status);
        }
      }
      break;
    case Mutation::Kind::kSetLifecycle:
      if (!mutation.lifecycle || lifecycle_name(*mutation.lifecycle).empty() ||
          (mutation.expected_resume_at_ms && *mutation.lifecycle != Lifecycle::kWaitingTool)) {
        return make_error(Code::kInvalidArgument, "invalid lifecycle or resume hint");
      }
      next.lifecycle = *mutation.lifecycle;
      next.expected_resume_at_ms = mutation.expected_resume_at_ms;
      break;
    default:
      return make_error(Code::kInvalidArgument, "unknown mutation kind");
  }
  result.versions.push_back(std::make_shared<const Version>(std::move(next)));
  return result;
}

SessionState prune(SessionState state, uint32_t keep_last) {
  const auto older = state.versions.size() - std::min<size_t>(state.versions.size(), keep_last);
  const auto cutoff = state.versions.begin() + static_cast<std::ptrdiff_t>(older);
  state.versions.erase(std::remove_if(state.versions.begin(), cutoff,
                                      [&](const auto& version) {
                                        return std::ranges::none_of(
                                            state.checkpoints, [&](const auto& binding) {
                                              return binding.second == version->version;
                                            });
                                      }),
                       cutoff);
  return state;
}

std::string_view lifecycle_name(Lifecycle lifecycle) {
  const auto index = static_cast<size_t>(lifecycle);
  return index < kLifecycleNames.size() ? kLifecycleNames[index] : std::string_view{};
}

Result<Lifecycle> parse_lifecycle(std::string_view name) {
  const auto found = std::ranges::find(kLifecycleNames, name);
  if (found == kLifecycleNames.end()) {
    return make_error(Code::kInvalidArgument, "unknown lifecycle");
  }
  return static_cast<Lifecycle>(found - kLifecycleNames.begin());
}

}
