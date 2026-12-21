// auth: bind a connection to a tenant and advertise effective limits
#include <openssl/crypto.h>

#include "net/gateway.h"

namespace vesta::net {

bool authenticate(const Config& config, const JsonValue& request) {
  const auto& token = request.get("token")->as_string();
  const auto& tenant = request.get("tenant_id")->as_string();
  const auto entry = config.tenant_tokens.find(tenant);
  return entry != config.tenant_tokens.end() && !token.empty() &&
         token.size() == entry->second.size() &&
         CRYPTO_memcmp(token.data(), entry->second.data(), token.size()) == 0;
}

std::string encode_auth(const Config& config) {
  const auto& wire = config.wire;
  const auto& limits = config.limits;
  return "{\"status\":\"OK\",\"result\":{\"retry_horizon_records\":\"" +
         std::to_string(config.retry_horizon_R) + "\",\"limits\":{" +
         "\"max_frame_bytes\":" + std::to_string(wire.max_frame_bytes) +
         ",\"max_response_bytes\":" + std::to_string(wire.max_response_bytes) +
         ",\"max_id_bytes\":" + std::to_string(limits.max_id_bytes) +
         ",\"max_key_bytes\":" + std::to_string(limits.max_key_bytes) +
         ",\"max_patches\":" + std::to_string(limits.max_patches) +
         ",\"max_checkpoints\":" + std::to_string(limits.max_checkpoints) +
         ",\"max_item_bytes\":\"" + std::to_string(limits.max_item_bytes) +
         "\",\"max_session_bytes\":\"" + std::to_string(limits.max_session_bytes) +
         "\",\"max_blob_chunk_bytes\":" + std::to_string(limits.blob_chunk_bytes) + "}}}";
}

}
