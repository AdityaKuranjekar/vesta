// schema: request field tables, request-to-mutation mapping and response encoders
// SPEC: spec.md#client-wire-protocol-v1
#include "vesta/net/schema.h"

#include <openssl/evp.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace vesta::net {
namespace {

constexpr std::array<FieldSpec, 3> kAuthFields = {{
    {"op", JsonValue::Kind::kString, true},
    {"tenant_id", JsonValue::Kind::kString, true},
    {"token", JsonValue::Kind::kString, true},
}};

constexpr std::array<FieldSpec, 4> kCreateDeleteFields = {{
    {"op", JsonValue::Kind::kString, true},
    {"session_id", JsonValue::Kind::kString, true},
    {"expected_version", JsonValue::Kind::kString, true},
    {"operation_id", JsonValue::Kind::kString, true},
}};

constexpr std::array<FieldSpec, 6> kCommitFields = {{
    {"op", JsonValue::Kind::kString, true},
    {"session_id", JsonValue::Kind::kString, true},
    {"expected_version", JsonValue::Kind::kString, true},
    {"operation_id", JsonValue::Kind::kString, true},
    {"patches", JsonValue::Kind::kArray, true},
    {"checkpoint", JsonValue::Kind::kObject, false},
}};

constexpr std::array<FieldSpec, 6> kSetLifecycleFields = {{
    {"op", JsonValue::Kind::kString, true},
    {"session_id", JsonValue::Kind::kString, true},
    {"expected_version", JsonValue::Kind::kString, true},
    {"operation_id", JsonValue::Kind::kString, true},
    {"lifecycle", JsonValue::Kind::kString, true},
    {"expected_resume_at", JsonValue::Kind::kInt, false},
}};

constexpr std::array<FieldSpec, 4> kGetFields = {{
    {"op", JsonValue::Kind::kString, true},
    {"session_id", JsonValue::Kind::kString, true},
    {"version", JsonValue::Kind::kString, false},
    {"checkpoint", JsonValue::Kind::kString, false},
}};

constexpr std::array<FieldSpec, 7> kGetBlobFields = {{
    {"op", JsonValue::Kind::kString, true},
    {"session_id", JsonValue::Kind::kString, true},
    {"version", JsonValue::Kind::kString, true},
    {"key", JsonValue::Kind::kString, true},
    {"item_index", JsonValue::Kind::kString, true},
    {"offset", JsonValue::Kind::kString, true},
    {"length", JsonValue::Kind::kString, true},
}};

constexpr std::array<FieldSpec, 1> kNoExtraFields = {{
    {"op", JsonValue::Kind::kString, true},
}};

constexpr std::array<FieldSpec, 3> kPatchFields = {{
    {"kind", JsonValue::Kind::kString, true},
    {"key", JsonValue::Kind::kString, true},
    {"value", JsonValue::Kind::kString, false},
}};

constexpr std::array<FieldSpec, 2> kCheckpointFields = {{
    {"action", JsonValue::Kind::kString, true},
    {"name", JsonValue::Kind::kString, true},
}};

std::span<const FieldSpec> schema_for_op(Op op) {
  switch (op) {
    case Op::kAuth:
      return kAuthFields;
    case Op::kCreate:
    case Op::kDelete:
      return kCreateDeleteFields;
    case Op::kCommit:
      return kCommitFields;
    case Op::kSetLifecycle:
      return kSetLifecycleFields;
    case Op::kGet:
      return kGetFields;
    case Op::kGetBlob:
      return kGetBlobFields;
    case Op::kHealth:
    case Op::kStats:
      return kNoExtraFields;
  }
  return {};
}

int lower_hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  return -1;
}

Result<std::array<std::byte, 16>> parse_operation_id(std::string_view hex) {
  if (hex.size() != 32) {
    return make_error(Code::kInvalidArgument, "operation_id must be 32 lowercase hex digits");
  }
  std::array<std::byte, 16> out{};
  for (size_t i = 0; i < 16; ++i) {
    const int hi = lower_hex_val(hex[i * 2]);
    const int lo = lower_hex_val(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0) {
      return make_error(Code::kInvalidArgument, "operation_id must be lowercase hex");
    }
    out[i] = static_cast<std::byte>((static_cast<unsigned>(hi) << 4U) | static_cast<unsigned>(lo));
  }
  return out;
}

Result<std::array<std::byte, 32>> sha256_raw(std::string_view raw_bytes) {
  std::array<std::byte, 32> digest{};
  unsigned int digest_len = 0;
  const void* ptr = raw_bytes.empty() ? static_cast<const void*>("") : raw_bytes.data();
  const int ok = EVP_Digest(ptr, raw_bytes.size(), reinterpret_cast<unsigned char*>(digest.data()),
                            &digest_len, EVP_sha256(), nullptr);
  if (ok != 1 || digest_len != digest.size()) {
    return make_error(Code::kIoError, "sha256 digest failed");
  }
  return digest;
}

std::string hex_encode_lower(std::span<const std::byte> bytes) {
  constexpr std::string_view kHex = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (std::byte b : bytes) {
    const uint8_t u = static_cast<uint8_t>(b);
    out.push_back(kHex[(u >> 4U) & 0x0FU]);
    out.push_back(kHex[u & 0x0FU]);
  }
  return out;
}

std::string_view wire_lifecycle_name(session::Lifecycle lc) {
  switch (lc) {
    case session::Lifecycle::kIdle:
      return "IDLE";
    case session::Lifecycle::kRunning:
      return "RUNNING";
    case session::Lifecycle::kWaitingTool:
      return "WAITING_TOOL";
    case session::Lifecycle::kComplete:
      return "COMPLETE";
  }
  return "IDLE";
}

Result<session::Lifecycle> parse_wire_lifecycle(std::string_view name) {
  if (name == "IDLE") return session::Lifecycle::kIdle;
  if (name == "RUNNING") return session::Lifecycle::kRunning;
  if (name == "WAITING_TOOL") return session::Lifecycle::kWaitingTool;
  if (name == "COMPLETE") return session::Lifecycle::kComplete;
  return make_error(Code::kInvalidArgument, "unknown lifecycle");
}

Result<session::Patch> parse_patch(const JsonValue& obj) {
  const Status st = check_fields(obj, kPatchFields);
  if (!st.ok()) return std::unexpected(st);

  const std::string& kind_str = obj.get("kind")->as_string();
  const std::string& key = obj.get("key")->as_string();
  const JsonValue* val = obj.get("value");

  session::Patch patch;
  patch.key = key;
  if (kind_str == "set" || kind_str == "append") {
    if (val == nullptr) {
      return make_error(Code::kInvalidArgument, "patch value required for set/append");
    }
    auto bytes = val->as_bytes();
    if (!bytes.has_value()) return std::unexpected(bytes.error());
    patch.kind = (kind_str == "set") ? session::Patch::Kind::kSet : session::Patch::Kind::kAppend;
    std::string inline_bytes;
    if (!bytes->empty()) {
      inline_bytes.assign(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    }
    patch.value = session::Item{std::move(inline_bytes)};
    return patch;
  }
  if (kind_str == "delete-key") {
    if (val != nullptr) {
      return make_error(Code::kInvalidArgument, "delete-key patch must not have value");
    }
    patch.kind = session::Patch::Kind::kDeleteKey;
    return patch;
  }
  return make_error(Code::kInvalidArgument, "unknown patch kind");
}

Result<session::CheckpointAction> parse_checkpoint(const JsonValue& obj) {
  const Status st = check_fields(obj, kCheckpointFields);
  if (!st.ok()) return std::unexpected(st);

  const std::string& action_str = obj.get("action")->as_string();
  session::CheckpointAction cp;
  cp.name = obj.get("name")->as_string();
  if (action_str == "bind") {
    cp.kind = session::CheckpointAction::Kind::kBind;
    return cp;
  }
  if (action_str == "drop") {
    cp.kind = session::CheckpointAction::Kind::kDrop;
    return cp;
  }
  return make_error(Code::kInvalidArgument, "unknown checkpoint action");
}

std::string encode_u64_string(uint64_t v) { return '"' + std::to_string(v) + '"'; }

}  // namespace

Result<Op> parse_op(const JsonValue& request) {
  if (request.kind() != JsonValue::Kind::kObject) {
    return make_error(Code::kInvalidArgument, "request must be a json object");
  }
  const JsonValue* op_val = request.get("op");
  if (op_val == nullptr || op_val->kind() != JsonValue::Kind::kString) {
    return make_error(Code::kInvalidArgument, "missing or invalid op");
  }

  const std::string& op_str = op_val->as_string();
  Op op = Op::kHealth;
  if (op_str == "AUTH") {
    op = Op::kAuth;
  } else if (op_str == "CREATE") {
    op = Op::kCreate;
  } else if (op_str == "COMMIT") {
    op = Op::kCommit;
  } else if (op_str == "SET_LIFECYCLE") {
    op = Op::kSetLifecycle;
  } else if (op_str == "DELETE") {
    op = Op::kDelete;
  } else if (op_str == "GET") {
    op = Op::kGet;
  } else if (op_str == "GET_BLOB") {
    op = Op::kGetBlob;
  } else if (op_str == "HEALTH") {
    op = Op::kHealth;
  } else if (op_str == "STATS") {
    op = Op::kStats;
  } else {
    return make_error(Code::kInvalidArgument, "unknown op");
  }

  const Status st = check_fields(request, schema_for_op(op));
  if (!st.ok()) return std::unexpected(st);

  if (op == Op::kGet) {
    const JsonValue* version = request.get("version");
    const JsonValue* checkpoint = request.get("checkpoint");
    if (version != nullptr && checkpoint != nullptr) {
      return make_error(Code::kInvalidArgument, "get accepts at most one of version or checkpoint");
    }
    if (version != nullptr) {
      auto parsed = version->as_u64_string();
      if (!parsed.has_value()) return std::unexpected(parsed.error());
    }
  } else if (op == Op::kGetBlob) {
    for (std::string_view field : {"version", "item_index", "offset", "length"}) {
      auto parsed = request.get(field)->as_u64_string();
      if (!parsed.has_value()) return std::unexpected(parsed.error());
    }
  }

  return op;
}

Result<session::Mutation> request_to_mutation(const JsonValue& request, std::string_view tenant,
                                              std::string_view raw_bytes) {
  auto op = parse_op(request);
  if (!op.has_value()) return std::unexpected(op.error());

  session::Mutation m;
  switch (*op) {
    case Op::kCreate:
      m.kind = session::Mutation::Kind::kCreate;
      break;
    case Op::kCommit:
      m.kind = session::Mutation::Kind::kCommit;
      break;
    case Op::kSetLifecycle:
      m.kind = session::Mutation::Kind::kSetLifecycle;
      break;
    case Op::kDelete:
      m.kind = session::Mutation::Kind::kDelete;
      break;
    case Op::kAuth:
    case Op::kGet:
    case Op::kGetBlob:
    case Op::kHealth:
    case Op::kStats:
      return make_error(Code::kInvalidArgument, "op is not a mutation");
  }

  m.tenant = std::string(tenant);
  m.session = request.get("session_id")->as_string();

  auto exp_ver = request.get("expected_version")->as_u64_string();
  if (!exp_ver.has_value()) return std::unexpected(exp_ver.error());
  m.expected_version = *exp_ver;

  auto op_id = parse_operation_id(request.get("operation_id")->as_string());
  if (!op_id.has_value()) return std::unexpected(op_id.error());
  m.op_id = *op_id;

  auto fp = sha256_raw(raw_bytes);
  if (!fp.has_value()) return std::unexpected(fp.error());
  m.request_fingerprint = *fp;

  if (*op == Op::kCommit) {
    const auto& patches = request.get("patches")->as_array();
    m.patches.reserve(patches.size());
    for (const JsonValue& p : patches) {
      auto parsed = parse_patch(p);
      if (!parsed.has_value()) return std::unexpected(parsed.error());
      m.patches.push_back(std::move(*parsed));
    }
    if (const JsonValue* cp = request.get("checkpoint"); cp != nullptr) {
      auto parsed_cp = parse_checkpoint(*cp);
      if (!parsed_cp.has_value()) return std::unexpected(parsed_cp.error());
      m.checkpoint = std::move(*parsed_cp);
    }
  } else if (*op == Op::kSetLifecycle) {
    auto lc = parse_wire_lifecycle(request.get("lifecycle")->as_string());
    if (!lc.has_value()) return std::unexpected(lc.error());
    m.lifecycle = *lc;
    if (const JsonValue* resume = request.get("expected_resume_at"); resume != nullptr) {
      if (*lc != session::Lifecycle::kWaitingTool) {
        return make_error(Code::kInvalidArgument,
                          "expected_resume_at is only valid for WAITING_TOOL");
      }
      m.expected_resume_at_ms = resume->as_int();
    }
  }

  return m;
}

std::string encode_error(const Status& status) {
  std::string out = "{\"status\":";
  out += json_quote(code_name(status.code));
  if (status.code == Code::kVersionConflict || status.current_version != 0) {
    out += ",\"current_version\":";
    out += encode_u64_string(status.current_version);
  }
  out += ",\"message\":";
  out += json_quote(status.msg);
  out.push_back('}');
  return out;
}

std::string encode_mutation_ok(const session::MutationResult& result) {
  std::string out = "{\"status\":\"OK\",\"result\":{\"version\":";
  out += encode_u64_string(result.version);
  out += ",\"wal_seq\":";
  out += encode_u64_string(result.wal_seq);
  out += "}}";
  return out;
}

std::string encode_get_ok(const session::Version& version) {
  std::string out = "{\"status\":\"OK\",\"result\":{\"version\":";
  out += encode_u64_string(version.version);
  out += ",\"state\":{";
  bool first_key = true;
  for (const auto& [key, items] : version.state) {
    if (!first_key) out.push_back(',');
    first_key = false;
    out += json_quote(key);
    out += ":[";
    for (size_t i = 0; i < items.size(); ++i) {
      if (i > 0) out.push_back(',');
      if (std::holds_alternative<std::string>(items[i].v)) {
        const auto& s = std::get<std::string>(items[i].v);
        const auto bytes = std::as_bytes(std::span<const char>(s.data(), s.size()));
        out += "{\"inline\":";
        out += json_quote(base64_encode(bytes));
        out.push_back('}');
      } else {
        const auto& ref = std::get<session::BlobRef>(items[i].v);
        out += "{\"blob\":";
        out += json_quote(hex_encode_lower(ref.sha256));
        out += ",\"length\":";
        out += encode_u64_string(ref.length);
        out.push_back('}');
      }
    }
    out.push_back(']');
  }
  out += "},\"lifecycle\":";
  out += json_quote(wire_lifecycle_name(version.lifecycle));
  if (version.expected_resume_at_ms.has_value()) {
    out += ",\"expected_resume_at\":";
    out += std::to_string(*version.expected_resume_at_ms);
  }
  out += ",\"updated_at\":";
  out += std::to_string(version.updated_at_ms);
  out += "}}";
  return out;
}

std::string encode_blob_slice(std::string_view bytes) {
  const auto span = std::as_bytes(std::span<const char>(bytes.data(), bytes.size()));
  std::string out = "{\"status\":\"OK\",\"result\":{\"data\":";
  out += json_quote(base64_encode(span));
  out += "}}";
  return out;
}

std::string encode_health(bool ready) {
  return ready ? R"({"status":"OK","result":{"ready":true}})"
               : R"({"status":"OK","result":{"ready":false}})";
}

}  // namespace vesta::net
