// dispatch: translate validated tenant-bound operations into engine calls
#include "net/gateway.h"

namespace vesta::net {

std::string wire_error(Status status, bool admitted) {
  if (status.code == Code::kIoError) {
    status.code = admitted ? Code::kOutcomeUnknown : Code::kUnavailable;
  }
  if (status.code == Code::kCorruption) status.code = Code::kUnavailable;
  status.msg.clear();
  if (status.code != Code::kVersionConflict) status.current_version = 0;
  return encode_error(status);
}

namespace {

uint64_t number(const JsonValue& request, std::string_view name) {
  return *request.get(name)->as_u64_string();
}

std::string stats_json(const storage::Stats& stats, const cache::CacheStats& cache) {
  std::string result = R"({"status":"OK","result":{)";
  const std::pair<std::string_view, uint64_t> counters[] = {
      {"sessions", stats.sessions},
      {"live_versions", stats.live_versions},
      {"commits", stats.commits},
      {"conflicts", stats.conflicts},
      {"retry_hits", stats.retry_hits},
      {"wal_bytes", stats.wal_bytes},
      {"blobs", stats.blobs},
      {"blob_bytes", stats.blob_bytes},
      {"cache_reserved", cache.reserved},
      {"cache_occupied", cache.occupied},
      {"cache_hits", cache.hits},
      {"cache_misses", cache.misses},
      {"cache_evictions", cache.evictions},
      {"wasted_prefetch", cache.wasted_prefetch}};
  for (const auto& [name, value] : counters) {
    result += json_quote(name) + ":\"" + std::to_string(value) + "\",";
  }
  result.back() = '}';
  return result + '}';
}

}

Dispatch engine_dispatch(storage::Engine& engine, cache::Cache* cache, const Config& config) {
  return [&engine, cache, limits = config.limits,
          hint_ttl_ms = config.wire.hint_ttl_ms](Op op, const JsonValue& request,
                                               const std::string& tenant, std::string_view raw,
                                               Reply reply) {
    switch (op) {
      case Op::kHealth:
        reply(encode_health(engine.write_path_open()));
        return;
      case Op::kStats:
        reply(stats_json(engine.stats(tenant), cache ? cache->stats(tenant) : cache::CacheStats{}));
        return;
      case Op::kGet: {
        std::optional<uint64_t> version;
        std::optional<std::string> checkpoint;
        if (request.get("version")) version = number(request, "version");
        if (const auto* name = request.get("checkpoint")) checkpoint = name->as_string();
        auto got = engine.get(tenant, request.get("session_id")->as_string(), version, checkpoint);
        reply(got ? encode_get_ok(*got) : wire_error(got.error()));
        return;
      }
      case Op::kGetBlob:
        reply(dispatch_blob(engine, cache, limits, request, tenant));
        return;
      case Op::kAuth:
        reply(wire_error(make_status(Code::kInvalidArgument)));
        return;
      default:
        break;
    }

    auto mutation = request_to_mutation(request, tenant, raw);
    if (!mutation) {
      reply(wire_error(mutation.error()));
      return;
    }
    if (!engine.write_path_open()) {
      reply(wire_error(make_status(Code::kUnavailable)));
      return;
    }
    const bool update_hint = cache && op != Op::kCreate;
    auto session_id = update_hint ? mutation->session : std::string{};
    engine.submit(std::move(*mutation),
                  [&engine, cache, tenant, session_id = std::move(session_id), update_hint,
                   hint_ttl_ms, reply = std::move(reply)](auto result) {
      if (result && update_hint) {
        dispatch_hint(engine, *cache, tenant, session_id, result->version, hint_ttl_ms);
      }
      reply(result ? encode_mutation_ok(*result) : wire_error(result.error(), true));
    });
  };
}

}
