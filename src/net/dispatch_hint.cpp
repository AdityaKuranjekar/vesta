// dispatch_hint: publish cache hints from committed lifecycle state
#include <limits>

#include "net/gateway.h"

namespace vesta::net {

void dispatch_hint(storage::Engine& engine, cache::Cache& cache, const std::string& tenant,
                   const std::string& session_id, uint64_t version, uint32_t ttl_ms) {
  const auto pinned = engine.root();
  const auto found = pinned->sessions->find(storage::Key{tenant, session_id});
  if (found == pinned->sessions->end()) return;
  if (found->second->versions.empty()) {
    cache.hint(tenant, session_id, {session::Lifecycle::kIdle, std::nullopt, version});
    return;
  }

  const auto& head = *found->second->versions.back();
  if (head.version != version) return;

  auto expiry = head.expected_resume_at_ms;
  if (head.lifecycle == session::Lifecycle::kWaitingTool && !expiry) {
    constexpr auto max_time = std::numeric_limits<int64_t>::max();
    expiry = head.updated_at_ms > max_time - ttl_ms ? max_time : head.updated_at_ms + ttl_ms;
  }
  cache.hint(tenant, session_id, {head.lifecycle, expiry, head.version});
}

}
