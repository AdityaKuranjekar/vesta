// engine: option validation, pinned-root reads and stats over the commit pipeline
#include "vesta/storage/engine.h"

namespace vesta::storage {

Status validate_options(const Options& options) {
  if (options.batch_max_records == 0 || options.queue_max_items == 0 ||
      options.queue_max_bytes == 0) {
    return make_status(Code::kInvalidArgument, "batch count and queue limits must be positive");
  }
  if (options.K == 0 || options.retry_horizon_R == 0 || options.segment_max_bytes == 0) {
    return make_status(Code::kInvalidArgument, "K, retry horizon and segment size must be positive");
  }
  return {};
}
Result<session::Version> Engine::get(const std::string& tenant, const std::string& session,
                                     std::optional<uint64_t> version,
                                     std::optional<std::string> checkpoint) {
  if (version && checkpoint) {
    return make_error(Code::kInvalidArgument, "version and checkpoint are mutually exclusive");
  }
  const auto pinned = root();
  const auto found = pinned->sessions->find(Key{tenant, session});
  if (found == pinned->sessions->end() || found->second->versions.empty()) {
    return make_error(Code::kNotFound, "session not found");
  }
  const auto& state = *found->second;
  uint64_t wanted = state.versions.back()->version;
  if (checkpoint) {
    const auto cp = state.checkpoints.find(*checkpoint);
    if (cp == state.checkpoints.end()) {
      return make_error(Code::kNotFound, "checkpoint not found");
    }
    wanted = cp->second;
  } else if (version) {
    wanted = *version;
  }
  for (const auto& candidate : state.versions) {
    if (candidate->version == wanted) {
      return *candidate;
    }
  }
  return make_error(Code::kNotFound, "version not retained", state.versions.back()->version);
}
Result<std::string> Engine::get_blob(const std::string&, const std::string&, uint64_t,
                                     const std::string&, uint32_t, uint64_t, uint64_t) {
  unimplemented("Engine::get_blob");
}
Result<std::string> Engine::read_blob_for_cache(const std::string&,
                                                const std::array<std::byte, 32>&, uint64_t) {
  unimplemented("Engine::read_blob_for_cache");
}
Status Engine::snapshot_now() { unimplemented("Engine::snapshot_now"); }
Stats Engine::stats(const std::string& tenant) const {
  Stats out;
  for (const auto& [key, state] : *root()->sessions) {
    if (key.first == tenant && !state->versions.empty()) {
      ++out.sessions;
      out.live_versions += state->versions.size();
    }
  }
  return out;
}

}
