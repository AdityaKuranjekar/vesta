// dispatch_blob: authorize blob slices before accessing the payload cache
#include <algorithm>
#include <limits>

#include "net/gateway.h"

namespace vesta::net {

std::string dispatch_blob(storage::Engine& engine, cache::Cache* cache,
                          const session::Limits& limits, const JsonValue& request,
                          const std::string& tenant) {
  const auto item = *request.get("item_index")->as_u64_string();
  const auto length = *request.get("length")->as_u64_string();
  if (item > std::numeric_limits<uint32_t>::max()) {
    return wire_error(make_status(Code::kInvalidArgument));
  }
  if (length > limits.blob_chunk_bytes) {
    return wire_error(make_status(Code::kLimitExceeded));
  }

  const auto& session_id = request.get("session_id")->as_string();
  const auto version = *request.get("version")->as_u64_string();
  const auto& key = request.get("key")->as_string();
  const auto offset = *request.get("offset")->as_u64_string();
  if (!cache) {
    auto got = engine.get_blob(tenant, session_id, version, key, static_cast<uint32_t>(item),
                               offset, length);
    return got ? encode_blob_slice(*got) : wire_error(got.error());
  }

  const auto pinned = engine.root();
  const auto found = pinned->sessions->find(storage::Key{tenant, session_id});
  if (found == pinned->sessions->end() || found->second->versions.empty()) {
    return wire_error(make_status(Code::kNotFound));
  }
  const auto& versions = found->second->versions;
  const auto match = std::ranges::find_if(
      versions, [version](const auto& candidate) { return candidate->version == version; });
  if (match == versions.end()) {
    return wire_error(make_status(Code::kNotFound));
  }
  const auto entry = (*match)->state.find(key);
  if (entry == (*match)->state.end() || item >= entry->second.size()) {
    return wire_error(make_status(Code::kNotFound));
  }
  const auto* ref = std::get_if<session::BlobRef>(&entry->second[item].v);
  if (!ref || offset > ref->length || length > ref->length - offset) {
    return wire_error(make_status(Code::kInvalidArgument));
  }

  auto bytes = cache->get({tenant, session_id, version, ref->sha256}, [&](const cache::Key& id) {
    return engine.read_blob_for_cache(id.tenant, id.digest, ref->length);
  });
  if (!bytes) return wire_error(bytes.error());
  if ((*bytes)->size() != ref->length) {
    return wire_error(make_status(Code::kCorruption));
  }
  return encode_blob_slice(std::string_view(**bytes).substr(offset, length));
}

}
