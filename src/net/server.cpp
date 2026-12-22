// server: validate gateway limits and connect TCP dispatch to storage
#include "net/gateway.h"
#include "vesta/net/frame.h"
#include "vesta/wal/format.h"

namespace vesta::net {

Status validate_config(const Config& config, const storage::Options& options) {
  const auto& wire = config.wire;
  const auto& json = config.json;
  const auto& limits = config.limits;
  const auto& store = options.limits;
  if (config.listen_address.empty() || (config.io_threads == 0U) || (wire.max_frame_bytes == 0U) ||
      (wire.max_response_bytes == 0U) || (wire.max_connections == 0U) ||
      (wire.queue_max_items == 0U) || (wire.queue_max_bytes == 0U) ||
      (wire.queue_timeout_ms == 0U) || (wire.request_timeout_ms == 0U) ||
      (wire.partial_frame_timeout_ms == 0U) || (wire.outbound_bytes_cap == 0U) ||
      (wire.hint_ttl_ms == 0U) || (json.max_depth == 0U) || (json.max_string_bytes == 0U) ||
      (json.max_total_bytes == 0U) || (limits.max_id_bytes == 0U) || (limits.max_key_bytes == 0U) ||
      (limits.max_patches == 0U) || (limits.max_checkpoints == 0U) ||
      (limits.max_item_bytes == 0U) || (limits.max_session_bytes == 0U) ||
      (limits.max_get_bytes == 0U) || (limits.blob_chunk_bytes == 0U) ||
      (limits.max_record_bytes == 0U) || (limits.blob_inline_threshold == 0U) ||
      (options.K == 0U) || (config.retry_horizon_R == 0U) || (options.batch_max_records == 0U) ||
      (options.batch_max_us == 0U) || (options.blob_grace_ms == 0U)) {
    return make_status(Code::kInvalidArgument, "limits must be positive");
  }

  const auto encoded_slice =
      (4ULL * ((limits.blob_chunk_bytes + 2ULL) / 3ULL)) + encode_blob_slice("").size();
  if (limits.blob_inline_threshold > limits.max_item_bytes ||
      limits.max_item_bytes > limits.max_session_bytes ||
      limits.blob_chunk_bytes > limits.max_item_bytes ||
      limits.max_get_bytes > wire.max_response_bytes || encoded_slice > wire.max_response_bytes ||
      uint64_t{wire.max_response_bytes} + kFrameHeaderLen > wire.outbound_bytes_cap ||
      uint64_t{wire.max_frame_bytes} + kFrameHeaderLen > wire.queue_max_bytes ||
      wire.max_frame_bytes > json.max_total_bytes || json.max_string_bytes > json.max_total_bytes ||
      wire.queue_timeout_ms > wire.request_timeout_ms ||
      uint64_t{limits.max_record_bytes} + wal::kSegHeaderLen > options.segment_max_bytes ||
      encode_auth(config).size() > wire.max_response_bytes) {
    return make_status(Code::kInvalidArgument, "inconsistent gateway limits");
  }

  if (options.retry_horizon_R != config.retry_horizon_R ||
      options.queue_max_items != wire.queue_max_items ||
      options.queue_max_bytes != wire.queue_max_bytes ||
      options.blob_inline_threshold != limits.blob_inline_threshold ||
      store.max_id_bytes != limits.max_id_bytes || store.max_key_bytes != limits.max_key_bytes ||
      store.max_patches != limits.max_patches || store.max_checkpoints != limits.max_checkpoints ||
      store.max_item_bytes != limits.max_item_bytes ||
      store.max_session_bytes != limits.max_session_bytes ||
      store.max_get_bytes != limits.max_get_bytes ||
      store.blob_chunk_bytes != limits.blob_chunk_bytes ||
      store.max_record_bytes != limits.max_record_bytes ||
      store.blob_inline_threshold != limits.blob_inline_threshold) {
    return make_status(Code::kInvalidArgument, "gateway and storage limits differ");
  }
  for (const auto& [tenant, token] : config.tenant_tokens) {
    if (tenant.empty() || tenant.size() > limits.max_id_bytes || token.empty() ||
        token.size() > json.max_string_bytes) {
      return make_status(Code::kInvalidArgument, "invalid tenant credentials");
    }
  }
  return {};
}

struct Server::Impl {
  Impl(storage::Engine& engine, cache::Cache& cache, Config config, Clock& clock)
      : settings(std::move(config)),
        gateway(settings, engine_dispatch(engine, &cache, settings), clock) {}

  Config settings;
  Gateway gateway;
};

Server::Server(storage::Engine& engine, cache::Cache& cache, Config config, Clock& clock)
    : impl_(std::make_unique<Impl>(engine, cache, std::move(config), clock)) {}

Server::~Server() = default;
void Server::run() { impl_->gateway.run(); }
void Server::stop() { impl_->gateway.stop(); }
uint16_t Server::bound_port() const { return impl_->gateway.bound_port(); }

}
