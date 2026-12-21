// wal_payload: canonical JSON for session mutation records
// SPEC: spec.md#wal-format-v1
#include <algorithm>
#include <limits>
#include <span>

#include "vesta/net/json.h"
#include "vesta/session/model.h"

namespace vesta::session {
namespace {

using net::json_quote;
using net::JsonValue;

constexpr std::array<std::string_view, 4> kMutations{"CREATE", "COMMIT", "SET_LIFECYCLE", "DELETE"};
constexpr std::array<std::string_view, 3> kPatches{"set", "append", "delete-key"};
constexpr std::array<std::string_view, 2> kActions{"bind", "drop"};
constexpr std::string_view kHex = "0123456789abcdef";

std::string hex(std::span<const std::byte> bytes) {
  std::string text;
  text.reserve(bytes.size() * 2);
  for (const auto byte : bytes) {
    const auto value = std::to_integer<unsigned>(byte);
    text += kHex[value >> 4];
    text += kHex[value & 15];
  }
  return text;
}

const JsonValue& field(const JsonValue& object, std::string_view key) {
  static const JsonValue missing;
  const auto* value = object.get(key);
  return value ? *value : missing;
}

bool read_hex(const JsonValue& value, std::span<std::byte> bytes) {
  const auto& text = value.as_string();
  if (text.size() != bytes.size() * 2) {
    return false;
  }
  for (size_t i = 0; i < bytes.size(); ++i) {
    const auto hi = kHex.find(text[2 * i]);
    const auto lo = kHex.find(text[2 * i + 1]);
    if (hi == kHex.npos || lo == kHex.npos) {
      return false;
    }
    bytes[i] = static_cast<std::byte>(hi * 16 + lo);
  }
  return true;
}

template <typename Kind, size_t N>
bool read_kind(const JsonValue& value, const std::array<std::string_view, N>& names, Kind& kind) {
  const auto found = std::ranges::find(names, value.as_string());
  if (found == names.end()) {
    return false;
  }
  kind = static_cast<Kind>(found - names.begin());
  return true;
}

std::string u64(uint64_t number) { return json_quote(std::to_string(number)); }

std::string encode_item(const Item& item) {
  if (const auto* inline_bytes = std::get_if<std::string>(&item.v)) {
    return "{\"inline\":" +
           json_quote(net::base64_encode(std::as_bytes(std::span(*inline_bytes)))) + "}";
  }
  const auto& blob = std::get<BlobRef>(item.v);
  return "{\"blob\":" + json_quote(hex(blob.sha256)) + ",\"length\":" + u64(blob.length) + "}";
}

bool read_patch(const JsonValue& object, Patch& patch) {
  if (!read_kind(field(object, "kind"), kPatches, patch.kind)) {
    return false;
  }
  patch.key = field(object, "key").as_string();
  const auto* value = object.get("value");
  if (patch.kind == Patch::Kind::kDeleteKey) {
    return value == nullptr;
  }
  if (!value) {
    return false;
  }
  if (const auto* inline_value = value->get("inline")) {
    auto bytes = inline_value->as_bytes();
    if (!bytes) {
      return false;
    }
    std::string content(bytes->size(), '\0');
    std::ranges::copy(*bytes, std::as_writable_bytes(std::span(content)).begin());
    patch.value = Item{std::move(content)};
    return true;
  }
  BlobRef blob;
  auto length = field(*value, "length").as_u64_string();
  if (!length || !read_hex(field(*value, "blob"), blob.sha256)) {
    return false;
  }
  blob.length = *length;
  patch.value = Item{blob};
  return true;
}

}

std::string encode_wal_payload(const Mutation& mutation, const MutationResult& result,
                               int64_t now_ms) {
  std::string out = "{";
  if (mutation.checkpoint) {
    out += "\"checkpoint\":{\"action\":" +
           json_quote(kActions.at(static_cast<size_t>(mutation.checkpoint->kind))) +
           ",\"name\":" + json_quote(mutation.checkpoint->name) + "},";
  }
  if (mutation.expected_resume_at_ms) {
    out += "\"expected_resume_at\":" + std::to_string(*mutation.expected_resume_at_ms) + ",";
  }
  out += "\"expected_version\":" + u64(mutation.expected_version) +
         ",\"kind\":" + json_quote(kMutations.at(static_cast<size_t>(mutation.kind)));
  if (mutation.lifecycle) {
    out += ",\"lifecycle\":" + json_quote(lifecycle_name(*mutation.lifecycle));
  }
  out += ",\"operation_id\":" + json_quote(hex(mutation.op_id)) + ",\"patches\":[";
  bool first = true;
  for (const auto& patch : mutation.patches) {
    if (!first) {
      out += ',';
    }
    first = false;
    out += "{\"key\":" + json_quote(patch.key) +
           ",\"kind\":" + json_quote(kPatches.at(static_cast<size_t>(patch.kind)));
    if (patch.value) {
      out += ",\"value\":" + encode_item(*patch.value);
    }
    out += '}';
  }
  out += "],\"request_fingerprint\":" + json_quote(hex(mutation.request_fingerprint)) +
         ",\"session_id\":" + json_quote(mutation.session) +
         ",\"tenant_id\":" + json_quote(mutation.tenant) +
         ",\"updated_at\":" + std::to_string(now_ms) + ",\"version\":" + u64(result.version) +
         ",\"wal_seq\":" + u64(result.wal_seq) + "}";
  return out;
}

Result<WalEntry> decode_wal_payload(std::string_view payload) {
  const auto malformed = make_error(Code::kCorruption, "invalid canonical WAL payload");
  constexpr auto max_bytes = std::numeric_limits<uint32_t>::max();
  auto object = net::parse_strict(payload, {16, max_bytes, max_bytes});
  if (!object || object->kind() != JsonValue::Kind::kObject) {
    return malformed;
  }
  WalEntry entry;
  auto& m = entry.m;
  const auto pre = field(*object, "expected_version").as_u64_string();
  const auto post = field(*object, "version").as_u64_string();
  const auto seq = field(*object, "wal_seq").as_u64_string();
  if (!pre || !post || !seq || !read_kind(field(*object, "kind"), kMutations, m.kind) ||
      !read_hex(field(*object, "operation_id"), m.op_id) ||
      !read_hex(field(*object, "request_fingerprint"), m.request_fingerprint)) {
    return malformed;
  }
  m.expected_version = *pre;
  entry.r = {*post, *seq};
  entry.now_ms = field(*object, "updated_at").as_int();
  m.session = field(*object, "session_id").as_string();
  m.tenant = field(*object, "tenant_id").as_string();
  if (const auto* resume = object->get("expected_resume_at")) {
    m.expected_resume_at_ms = resume->as_int();
  }
  if (const auto* lifecycle = object->get("lifecycle")) {
    auto parsed = parse_lifecycle(lifecycle->as_string());
    if (!parsed) {
      return malformed;
    }
    m.lifecycle = *parsed;
  }
  if (const auto* checkpoint = object->get("checkpoint")) {
    m.checkpoint.emplace();
    if (!read_kind(field(*checkpoint, "action"), kActions, m.checkpoint->kind)) {
      return malformed;
    }
    m.checkpoint->name = field(*checkpoint, "name").as_string();
  }
  for (const auto& patch : field(*object, "patches").as_array()) {
    if (!read_patch(patch, m.patches.emplace_back())) {
      return malformed;
    }
  }
  if (encode_wal_payload(m, entry.r, entry.now_ms) != payload) {
    return malformed;
  }
  return entry;
}

}
