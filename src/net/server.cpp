// server: validate gateway limits and connect TCP dispatch to storage
#include "net/gateway.h"
#include "vesta/net/frame.h"
#include "vesta/wal/format.h"

namespace vesta::net {

Status validate_config(const Config& config, const storage::Options& options) {
  const auto& w = config.wire;
  const auto& j = config.json;
  const auto& l = config.limits;
  const auto& s = options.limits;
  if (config.listen_address.empty() || !config.io_threads || !w.max_frame_bytes ||
      !w.max_response_bytes || !w.max_connections || !w.queue_max_items || !w.queue_max_bytes ||
      !w.queue_timeout_ms || !w.request_timeout_ms || !w.partial_frame_timeout_ms ||
      !w.outbound_bytes_cap || !w.hint_ttl_ms || !j.max_depth || !j.max_string_bytes ||
      !j.max_total_bytes || !l.max_id_bytes || !l.max_key_bytes || !l.max_patches ||
      !l.max_checkpoints || !l.max_item_bytes || !l.max_session_bytes || !l.max_get_bytes ||
      !l.blob_chunk_bytes || !l.max_record_bytes || !l.blob_inline_threshold || !options.K ||
      !config.retry_horizon_R || !options.batch_max_records || !options.batch_max_us ||
      !options.blob_grace_ms) {
    return make_status(Code::kInvalidArgument, "limits must be positive");
  }

  const auto encoded_slice =
      4ULL * ((l.blob_chunk_bytes + 2ULL) / 3ULL) + encode_blob_slice("").size();
  if (l.blob_inline_threshold > l.max_item_bytes || l.max_item_bytes > l.max_session_bytes ||
      l.blob_chunk_bytes > l.max_item_bytes || l.max_get_bytes > w.max_response_bytes ||
      encoded_slice > w.max_response_bytes ||
      uint64_t{w.max_response_bytes} + kFrameHeaderLen > w.outbound_bytes_cap ||
      uint64_t{w.max_frame_bytes} + kFrameHeaderLen > w.queue_max_bytes ||
      w.max_frame_bytes > j.max_total_bytes || j.max_string_bytes > j.max_total_bytes ||
      w.queue_timeout_ms > w.request_timeout_ms ||
      uint64_t{l.max_record_bytes} + wal::kSegHeaderLen > options.segment_max_bytes ||
      encode_auth(config).size() > w.max_response_bytes) {
    return make_status(Code::kInvalidArgument, "inconsistent gateway limits");
  }

  if (options.retry_horizon_R != config.retry_horizon_R ||
      options.queue_max_items != w.queue_max_items ||
      options.queue_max_bytes != w.queue_max_bytes ||
      options.blob_inline_threshold != l.blob_inline_threshold ||
      s.max_id_bytes != l.max_id_bytes || s.max_key_bytes != l.max_key_bytes ||
      s.max_patches != l.max_patches || s.max_checkpoints != l.max_checkpoints ||
      s.max_item_bytes != l.max_item_bytes || s.max_session_bytes != l.max_session_bytes ||
      s.max_get_bytes != l.max_get_bytes || s.blob_chunk_bytes != l.blob_chunk_bytes ||
      s.max_record_bytes != l.max_record_bytes ||
      s.blob_inline_threshold != l.blob_inline_threshold) {
    return make_status(Code::kInvalidArgument, "gateway and storage limits differ");
  }
  for (const auto& [tenant, token] : config.tenant_tokens) {
    if (tenant.empty() || tenant.size() > l.max_id_bytes || token.empty() ||
        token.size() > j.max_string_bytes) {
      return make_status(Code::kInvalidArgument, "invalid tenant credentials");
    }
  }
  return {};
}

struct Server::Impl {
  Impl(storage::Engine& engine, cache::Cache& cache, const Config& config, Clock& clock)
      : gateway(config, engine_dispatch(engine, &cache, config), clock) {}

  Gateway gateway;
};

Server::Server(storage::Engine& engine, cache::Cache& cache, Config config, Clock& clock)
    : impl_(std::make_unique<Impl>(engine, cache, std::move(config), clock)) {}

Server::~Server() = default;
void Server::run() { impl_->gateway.run(); }
void Server::stop() { impl_->gateway.stop(); }
uint16_t Server::bound_port() const { return impl_->gateway.bound_port(); }

}
