// manifest: durable store identity and replay settings
// SPEC: spec.md#snapshot-and-recovery
#include "manifest.h"

#include <filesystem>
#include <functional>
#include <limits>
#include <set>

#include "vesta/net/json.h"
#include "vesta/wal/segment_writer.h"

namespace vesta::storage {

Status guarded_metadata_write(fs::Fs& fs, const std::function<bool()>& write_path_open,
                              const std::function<void()>& close_write_path,
                              const std::function<Status(fs::Fs&)>& publish);

namespace {

inline std::string path_join(const std::string& dir, std::string_view name) {
  return (std::filesystem::path(dir) / name).string();
}

inline std::string hex(std::span<const std::byte> bytes) {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (auto byte : bytes) {
    const auto value = std::to_integer<unsigned>(byte);
    out += digits[value >> 4];
    out += digits[value & 15];
  }
  return out;
}

inline std::string decimal(uint64_t value) { return '"' + std::to_string(value) + '"'; }

template <class UInt>
void put_le(std::span<std::byte> bytes, UInt value) {
  for (size_t i = 0; i < sizeof(value); ++i) {
    bytes[i] = static_cast<std::byte>((value >> (8 * i)) & 0xff);
  }
}

template <class UInt>
UInt get_le(std::span<const std::byte> bytes) {
  UInt value = 0;
  for (size_t i = 0; i < sizeof(value); ++i) {
    value |= static_cast<UInt>(std::to_integer<UInt>(bytes[i]) << (8 * i));
  }
  return value;
}

using net::FieldSpec;
using net::JsonValue;
using Kind = JsonValue::Kind;

constexpr std::array kFields{
    FieldSpec{"store_uuid", Kind::kString, true}, FieldSpec{"epoch", Kind::kString, true},
    FieldSpec{"generation", Kind::kString, true}, FieldSpec{"settings", Kind::kObject, true},
    FieldSpec{"tenant_dirs", Kind::kArray, true},
};
constexpr std::array kSettings{
    FieldSpec{"keep_versions", Kind::kString, true},
    FieldSpec{"retry_horizon", Kind::kString, true},
    FieldSpec{"segment_max_bytes", Kind::kString, true},
    FieldSpec{"max_record_bytes", Kind::kString, true},
    FieldSpec{"blob_inline_threshold", Kind::kString, true},
};
constexpr net::JsonLimits kLimits{};

bool valid_tenant_dirs(const std::vector<std::string>& dirs) {
  std::set<std::string_view> seen;
  for (const auto& dir : dirs) {
    if (dir.empty() || dir == "." || dir == ".." || dir.find('/') != dir.npos ||
        dir.find('\0') != dir.npos || !seen.insert(dir).second) {
      return false;
    }
  }
  return true;
}

Result<Manifest> parse_manifest(std::string_view body) {
  const auto value = net::parse_strict(body, kLimits);
  if (!value || !net::check_fields(*value, kFields).ok()) {
    return make_error(Code::kCorruption, "invalid manifest object");
  }
  const auto& settings = *value->get("settings");
  if (!net::check_fields(settings, kSettings).ok()) {
    return make_error(Code::kCorruption, "invalid manifest settings");
  }

  const auto epoch = value->get("epoch")->as_u64_string();
  const auto generation = value->get("generation")->as_u64_string();
  const auto keep = settings.get("keep_versions")->as_u64_string();
  const auto horizon = settings.get("retry_horizon")->as_u64_string();
  const auto segment = settings.get("segment_max_bytes")->as_u64_string();
  const auto record = settings.get("max_record_bytes")->as_u64_string();
  const auto inline_threshold = settings.get("blob_inline_threshold")->as_u64_string();
  if (!epoch || *epoch == 0 || !generation || *generation == 0 || !keep ||
      *keep > std::numeric_limits<uint32_t>::max() || !horizon || !segment || !record ||
      *record > std::numeric_limits<uint32_t>::max() || !inline_threshold) {
    return make_error(Code::kCorruption, "invalid manifest scalar");
  }

  Manifest manifest;
  manifest.epoch = *epoch;
  manifest.generation = *generation;
  manifest.settings = {static_cast<uint32_t>(*keep), *horizon, *segment,
                       static_cast<uint32_t>(*record), *inline_threshold};
  const auto& encoded_uuid = value->get("store_uuid")->as_string();
  if (encoded_uuid.size() != 2 * manifest.uuid.size()) {
    return make_error(Code::kCorruption, "invalid manifest UUID");
  }
  constexpr std::string_view digits = "0123456789abcdef";
  for (size_t i = 0; i < manifest.uuid.size(); ++i) {
    const auto high = digits.find(encoded_uuid[i * 2]);
    const auto low = digits.find(encoded_uuid[i * 2 + 1]);
    if (high == digits.npos || low == digits.npos) {
      return make_error(Code::kCorruption, "invalid manifest UUID");
    }
    manifest.uuid[i] = static_cast<std::byte>(high * 16 + low);
  }

  for (const auto& entry : value->get("tenant_dirs")->as_array()) {
    if (entry.kind() != Kind::kString) return make_error(Code::kCorruption, "invalid tenant dir");
    manifest.tenant_dirs.push_back(entry.as_string());
  }
  if (!valid_tenant_dirs(manifest.tenant_dirs)) {
    return make_error(Code::kCorruption, "invalid manifest tenant directories");
  }
  return manifest;
}

}

Result<Manifest> Manifest::load(fs::Fs& fs, const std::string& dir) {
  const auto file = fs.open(path_join(dir, "MANIFEST"), fs::OpenMode::kRead);
  if (!file) return std::unexpected(file.error());
  const auto length = (*file)->size();
  if (!length) return std::unexpected(length.error());
  if (*length <= sizeof(uint32_t) || *length > kLimits.max_total_bytes + sizeof(uint32_t)) {
    return make_error(Code::kCorruption, "invalid manifest length");
  }
  std::string data(*length, '\0');
  auto bytes = std::as_writable_bytes(std::span(data));
  for (size_t offset = 0; offset < bytes.size();) {
    const auto n = (*file)->read_at(offset, bytes.subspan(offset));
    if (!n) return std::unexpected(n.error());
    if (*n == 0 || *n > bytes.size() - offset) {
      return make_error(Code::kCorruption, "short manifest read");
    }
    offset += *n;
  }
  const auto body_size = bytes.size() - sizeof(uint32_t);
  if (get_le<uint32_t>(bytes.last(sizeof(uint32_t))) != wal::crc32c(bytes.first(body_size))) {
    return make_error(Code::kCorruption, "invalid manifest checksum");
  }
  return parse_manifest(std::string_view(data).substr(0, body_size));
}

Status Manifest::publish(fs::Fs& fs, const std::string& dir, const Manifest& manifest) {
  if (manifest.epoch == 0 || manifest.generation == 0 || !valid_tenant_dirs(manifest.tenant_dirs)) {
    return make_status(Code::kInvalidArgument, "invalid manifest");
  }
  const auto& settings = manifest.settings;
  std::string data =
      R"({"store_uuid":")" + hex(manifest.uuid) + R"(","epoch":)" + decimal(manifest.epoch) +
      R"(,"generation":)" + decimal(manifest.generation) + R"(,"settings":{"keep_versions":)" +
      decimal(settings.keep_versions) + R"(,"retry_horizon":)" + decimal(settings.retry_horizon) +
      R"(,"segment_max_bytes":)" + decimal(settings.segment_max_bytes) + R"(,"max_record_bytes":)" +
      decimal(settings.max_record_bytes) + R"(,"blob_inline_threshold":)" +
      decimal(settings.blob_inline_threshold) + R"(},"tenant_dirs":[)";
  bool first = true;
  for (const auto& name : manifest.tenant_dirs) {
    if (!first) data += ',';
    first = false;
    data += net::json_quote(name);
    if (data.size() >= kLimits.max_total_bytes) {
      return make_status(Code::kLimitExceeded, "manifest too large");
    }
  }
  data += "]}";
  if (auto parsed = parse_manifest(data); !parsed) {
    return make_status(Code::kInvalidArgument, parsed.error().msg);
  }
  const auto crc = wal::crc32c(std::as_bytes(std::span(data)));
  const auto length = data.size();
  data.resize(length + sizeof(crc));
  auto bytes = std::as_writable_bytes(std::span(data));
  put_le(bytes.subspan(length), crc);
  return fs::atomic_publish(fs, dir, "MANIFEST", bytes);
}

Status publish_manifest(fs::Fs& fs, const std::string& dir, const Manifest& manifest,
                        const std::function<bool()>& write_path_open,
                        const std::function<void()>& close_write_path) {
  return guarded_metadata_write(fs, write_path_open, close_write_path, [&](fs::Fs& guarded) {
    return Manifest::publish(guarded, dir, manifest);
  });
}

Status format_store(fs::Fs& fs, const std::string& dir, std::array<std::byte, 16> uuid) {
  return format_store(fs, dir, uuid, ManifestSettings{});
}

Status format_store(fs::Fs& fs, const std::string& dir, std::array<std::byte, 16> uuid,
                    const ManifestSettings& settings) {
  auto store_path = std::filesystem::path(dir.empty() ? "." : dir).lexically_normal();
  if (store_path.filename().empty() && store_path.has_relative_path()) {
    store_path = store_path.parent_path();
  }
  const auto store = store_path.string();
  const auto exists = fs.exists(store);
  if (!exists) return exists.error();
  if (*exists) {
    const auto contents = fs.list(store);
    if (!contents) return contents.error();
    if (!contents->empty())
      return make_status(Code::kAlreadyExists, "store directory is not empty");
  } else if (auto created = fs.mkdir(store); !created.ok()) {
    return created;
  }
  auto parent = store_path.parent_path();
  if (parent.empty()) parent = ".";
  if (auto synced = fs.sync_dir(parent.string()); !synced.ok()) return synced;

  const auto wal_dir = path_join(store, "wal");
  const auto blobs = path_join(store, "blobs");
  for (const auto& child : {wal_dir, blobs}) {
    if (auto created = fs.mkdir(child); !created.ok()) return created;
  }
  if (auto synced = fs.sync_dir(store); !synced.ok()) return synced;
  if (auto synced = fs.sync_dir(blobs); !synced.ok()) return synced;
  auto active = wal::SegmentWriter::create(fs, wal_dir, {uuid, 1, 1});
  if (!active) return active.error();
  Manifest manifest;
  manifest.uuid = uuid;
  manifest.settings = settings;
  return Manifest::publish(fs, store, manifest);
}
}
