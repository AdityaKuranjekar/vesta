// ref_model: independent replay and retention of session versions
#include "support/ref_model.h"

#include <limits>
#include <set>

namespace vesta::test {

Code RefModel::replay(const session::Mutation& mutation, int64_t now_ms) {
  using namespace session;
  const auto head = versions.empty() ? uint64_t{0} : versions.rbegin()->first;
  if (mutation.kind == Mutation::Kind::kCreate) {
    if (head || tombstoned) {
      return Code::kAlreadyExists;
    }
  } else if (!head) {
    return Code::kNotFound;
  }
  if (mutation.expected_version != head) {
    return Code::kVersionConflict;
  }
  if (head == std::numeric_limits<uint64_t>::max()) {
    return Code::kLimitExceeded;
  }
  Version next = head ? versions.at(head) : Version{};
  next.version = head + 1;
  next.updated_at_ms = now_ms;
  switch (mutation.kind) {
    case Mutation::Kind::kCreate:
      break;
    case Mutation::Kind::kDelete:
      versions.clear();
      checkpoints.clear();
      tombstoned = true;
      return Code::kOk;
    case Mutation::Kind::kSetLifecycle:
      next.lifecycle = *mutation.lifecycle;
      next.expected_resume_at_ms = mutation.expected_resume_at_ms;
      break;
    case Mutation::Kind::kCommit:
      if (mutation.patches.empty() && !mutation.checkpoint) {
        return Code::kInvalidArgument;
      }
      for (const auto& patch : mutation.patches) {
        switch (patch.kind) {
          case Patch::Kind::kSet:
            next.state.insert_or_assign(patch.key, std::vector<Item>{*patch.value});
            break;
          case Patch::Kind::kAppend:
            next.state[patch.key].push_back(*patch.value);
            break;
          case Patch::Kind::kDeleteKey:
            next.state.erase(patch.key);
            break;
        }
      }
      if (mutation.checkpoint) {
        const auto& action = *mutation.checkpoint;
        if (action.kind == CheckpointAction::Kind::kBind) {
          if (!checkpoints.emplace(action.name, next.version).second) {
            return Code::kAlreadyExists;
          }
        } else if (!checkpoints.erase(action.name)) {
          return Code::kNotFound;
        }
      }
      break;
  }
  versions.emplace(next.version, std::move(next));
  return Code::kOk;
}

void RefModel::retain(uint32_t keep_last) {
  std::set<uint64_t> kept;
  for (auto it = versions.rbegin(); it != versions.rend() && kept.size() < keep_last; ++it) {
    kept.insert(it->first);
  }
  for (const auto& [name, version] : checkpoints) {
    kept.insert(version);
  }
  std::erase_if(versions, [&](const auto& entry) { return !kept.contains(entry.first); });
}

}
