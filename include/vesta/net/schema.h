// schema: request field tables, request-to-mutation mapping and response encoders
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "vesta/common/status.h"
#include "vesta/net/json.h"
#include "vesta/session/model.h"

namespace vesta::net {

enum class Op : uint8_t {
  kAuth,
  kCreate,
  kCommit,
  kSetLifecycle,
  kDelete,
  kGet,
  kGetBlob,
  kHealth,
  kStats
};

[[nodiscard]] Result<Op> parse_op(const JsonValue& request);

[[nodiscard]] Result<session::Mutation> request_to_mutation(const JsonValue& request,
                                                            std::string_view tenant,
                                                            std::string_view raw_bytes);

[[nodiscard]] std::string encode_error(const Status& status);
[[nodiscard]] std::string encode_mutation_ok(const session::MutationResult& result);
[[nodiscard]] std::string encode_get_ok(const session::Version& version);
[[nodiscard]] std::string encode_blob_slice(std::string_view bytes);
[[nodiscard]] std::string encode_health(bool ready);

}  // namespace vesta::net
