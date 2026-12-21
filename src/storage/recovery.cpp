// recovery: startup validation, snapshot load, WAL replay and tail repair
// SPEC: spec.md#snapshot-and-recovery
#include "storage/recovery.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <map>
#include <set>

#include "vesta/net/json.h"
#include "vesta/wal/segment_reader.h"

namespace vesta::storage {

Result<std::string_view> decode_snapshot_envelope(std::span<const std::byte> data);

namespace {

using net::JsonValue;
using Kind = JsonValue::Kind;

Status corrupt(std::string message) { return make_status(Code::kCorruption, std::move(message)); }

std::string join(const std::string& dir, std::string_view name) {
  return (std::filesystem::path(dir) / name).string();
}

bool settings_equal(const ManifestSettings& a, const ManifestSettings& b) {
  return a.keep_versions == b.keep_versions && a.retry_horizon == b.retry_horizon &&
         a.segment_max_bytes == b.segment_max_bytes && a.max_record_bytes == b.max_record_bytes &&
         a.blob_inline_threshold == b.blob_inline_threshold;
}

std::string hex(std::span<const std::byte> bytes) {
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

template <size_t N>
bool parse_hex(const JsonValue* value, std::array<std::byte, N>& out) {
  if (!value || value->kind() != Kind::kString || value->as_string().size() != N * 2) return false;
  const auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  const auto& text = value->as_string();
  for (size_t i = 0; i < N; ++i) {
    const int hi = nibble(text[2 * i]);
    const int lo = nibble(text[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<std::byte>(hi << 4 | lo);
  }
  return true;
}

const JsonValue* member(const JsonValue& object, std::string_view name, Kind kind) {
  if (object.kind() != Kind::kObject) return nullptr;
  const auto* value = object.get(name);
  return value && value->kind() == kind ? value : nullptr;
}

bool member_u64(const JsonValue& object, std::string_view name, uint64_t& out) {
  const auto* value = member(object, name, Kind::kString);
  if (!value) return false;
  const auto parsed = value->as_u64_string();
  if (!parsed) return false;
  out = *parsed;
  return true;
}

bool settings_from_json(const JsonValue& object, ManifestSettings& out) {
  uint64_t k = 0;
  uint64_t max_record = 0;
  if (!member_u64(object, "k", k) || !member_u64(object, "retry_horizon", out.retry_horizon) ||
      !member_u64(object, "segment_max_bytes", out.segment_max_bytes) ||
      !member_u64(object, "max_record_bytes", max_record) ||
      !member_u64(object, "blob_inline_threshold", out.blob_inline_threshold) ||
      k > std::numeric_limits<uint32_t>::max() || max_record > std::numeric_limits<uint32_t>::max()) {
    return false;
  }
  out.keep_versions = static_cast<uint32_t>(k);
  out.max_record_bytes = static_cast<uint32_t>(max_record);
  return true;
}

struct Builder {
  std::map<Key, std::shared_ptr<const session::SessionState>> sessions;
  std::set<Key> tombstones;
  RetryTable retries;
  std::vector<std::tuple<std::string, OpId, Fingerprint, session::MutationResult>> retry_list;
  uint64_t last_seq = 0;
};

Status load_version(const JsonValue& node, session::Version& out) {
  uint64_t version = 0;
  const auto* lifecycle = member(node, "lifecycle", Kind::kString);
  const auto* updated = member(node, "updated_at", Kind::kInt);
  const auto* state = member(node, "state", Kind::kObject);
  if (!member_u64(node, "version", version) || !lifecycle || !updated || !state) {
    return corrupt("invalid snapshot version");
  }
  const auto parsed = session::parse_lifecycle(lifecycle->as_string());
  if (!parsed) return corrupt("invalid snapshot lifecycle");
  out.version = version;
  out.lifecycle = *parsed;
  out.updated_at_ms = updated->as_int();
  if (const auto* resume = node.get("expected_resume_at")) {
    if (resume->kind() != Kind::kInt) return corrupt("invalid snapshot resume hint");
    out.expected_resume_at_ms = resume->as_int();
  }
  for (const auto& [key, list] : state->fields()) {
    if (list->kind() != Kind::kArray) return corrupt("invalid snapshot state");
    auto& items = out.state[std::string(key)];
    for (const auto& entry : list->as_array()) {
      if (const auto* inline_value = member(entry, "inline", Kind::kString)) {
        auto bytes = net::base64_decode(inline_value->as_string());
        if (!bytes) return corrupt("invalid snapshot inline value");
        items.push_back({std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size())});
      } else {
        session::BlobRef ref;
        if (!parse_hex(entry.get("blob"), ref.sha256) || !member_u64(entry, "length", ref.length)) {
          return corrupt("invalid snapshot blob reference");
        }
        items.push_back({ref});
      }
    }
  }
  return {};
}

Status load_snapshot(const JsonValue& body, const Manifest& manifest, Builder& out,
                     uint64_t& cut) {
  std::array<std::byte, 16> uuid{};
  uint64_t epoch = 0;
  ManifestSettings settings;
  const auto* replay = member(body, "replay_settings", Kind::kObject);
  if (!parse_hex(body.get("store_uuid"), uuid) || !member_u64(body, "cut_seq", cut) ||
      !member_u64(body, "epoch", epoch) || !replay || !settings_from_json(*replay, settings)) {
    return corrupt("invalid snapshot body");
  }
  if (uuid != manifest.uuid) return corrupt("snapshot store UUID mismatch");
  if (epoch != manifest.epoch) return corrupt("snapshot epoch mismatch");
  if (cut == 0 || cut >= std::numeric_limits<uint64_t>::max() - 1) {
    return corrupt("invalid snapshot cut");
  }
  if (!settings_equal(settings, manifest.settings)) {
    return make_status(Code::kInvalidArgument, "snapshot replay settings do not match manifest");
  }
  const auto* sessions = member(body, "sessions", Kind::kArray);
  const auto* tombstones = member(body, "tombstones", Kind::kArray);
  const auto* retries = member(body, "retries", Kind::kArray);
  if (!sessions || !tombstones || !retries) return corrupt("invalid snapshot body");

  for (const auto& node : sessions->as_array()) {
    const auto* tenant = member(node, "tenant", Kind::kString);
    const auto* name = member(node, "session", Kind::kString);
    const auto* versions = member(node, "versions", Kind::kArray);
    const auto* checkpoints = member(node, "checkpoints", Kind::kObject);
    if (!tenant || !name || !versions || !checkpoints || versions->as_array().empty()) {
      return corrupt("invalid snapshot session");
    }
    auto state = std::make_shared<session::SessionState>();
    for (const auto& entry : versions->as_array()) {
      auto version = std::make_shared<session::Version>();
      if (auto status = load_version(entry, *version); !status.ok()) return status;
      if (!state->versions.empty() && version->version <= state->versions.back()->version) {
        return corrupt("snapshot versions out of order");
      }
      state->versions.push_back(std::move(version));
    }
    for (const auto& [checkpoint, value] : checkpoints->fields()) {
      const auto bound = value->as_u64_string();
      if (value->kind() != Kind::kString || !bound ||
          std::ranges::none_of(state->versions, [&](const auto& v) { return v->version == *bound; })) {
        return corrupt("invalid snapshot checkpoint");
      }
      state->checkpoints.emplace(std::string(checkpoint), *bound);
    }
    const Key key{tenant->as_string(), name->as_string()};
    if (!out.sessions.emplace(key, std::move(state)).second) {
      return corrupt("duplicate snapshot session");
    }
  }
  for (const auto& node : tombstones->as_array()) {
    const auto* tenant = member(node, "tenant", Kind::kString);
    const auto* name = member(node, "session", Kind::kString);
    if (!tenant || !name) return corrupt("invalid snapshot tombstone");
    out.tombstones.insert({tenant->as_string(), name->as_string()});
  }
  for (const auto& node : retries->as_array()) {
    const auto* tenant = member(node, "tenant", Kind::kString);
    OpId op_id{};
    Fingerprint fingerprint{};
    session::MutationResult result;
    if (!tenant || !parse_hex(node.get("op_id"), op_id) ||
        !parse_hex(node.get("fingerprint"), fingerprint) ||
        !member_u64(node, "version", result.version) ||
        !member_u64(node, "wal_seq", result.wal_seq) || result.wal_seq == 0 ||
        result.wal_seq > cut) {
      return corrupt("invalid snapshot retry");
    }
    out.retries.insert(tenant->as_string(), op_id, fingerprint, result, result.wal_seq);
    out.retry_list.emplace_back(tenant->as_string(), op_id, fingerprint, result);
  }
  out.last_seq = cut;
  return {};
}

Status replay_record(const wal::RecordHeader& header, std::string_view payload,
                     const RecoveryOptions& options, const Manifest& manifest, Builder& out) {
  if (header.kind != wal::kRecKindMutation) return corrupt("unknown WAL record kind");
  const auto entry = session::decode_wal_payload(payload);
  if (!entry) return corrupt("WAL payload: " + entry.error().msg);
  if (entry->r.wal_seq != header.seq || entry->m.op_id != header.op_id) {
    return corrupt("WAL payload does not match record header");
  }
  const Key key{entry->m.tenant, entry->m.session};
  std::optional<session::SessionState> current;
  if (const auto found = out.sessions.find(key); found != out.sessions.end()) {
    current = *found->second;
  }
  const bool tombstoned = out.tombstones.contains(key);
  auto next = session::apply(current, tombstoned, entry->m, entry->now_ms, options.limits);
  if (!next) return corrupt("WAL replay rejected mutation: " + next.error().msg);
  if (entry->m.kind == session::Mutation::Kind::kDelete) {
    out.sessions.erase(key);
    out.tombstones.insert(key);
  } else {
    if (next->versions.empty() || next->versions.back()->version != entry->r.version) {
      return corrupt("WAL replay version mismatch");
    }
    auto pruned = session::prune(std::move(*next), manifest.settings.keep_versions);
    out.sessions[key] = std::make_shared<const session::SessionState>(std::move(pruned));
  }
  out.retries.insert(entry->m.tenant, entry->m.op_id, entry->m.request_fingerprint, entry->r,
                     header.seq);
  out.retry_list.emplace_back(entry->m.tenant, entry->m.op_id, entry->m.request_fingerprint,
                              entry->r);
  out.last_seq = header.seq;
  return {};
}

Status verify_blobs(fs::Fs& fs, const std::string& dir, const Manifest& manifest,
                    const Builder& built) {
  std::set<std::tuple<std::string, std::string, uint64_t>> seen;
  for (const auto& [key, state] : built.sessions) {
    for (const auto& version : state->versions) {
      for (const auto& [name, items] : version->state) {
        for (const auto& item : items) {
          const auto* ref = std::get_if<session::BlobRef>(&item.v);
          if (!ref) continue;
          if (!seen.emplace(key.first, hex(ref->sha256), ref->length).second) continue;
          const auto tenant = std::ranges::find(manifest.tenant_dirs, key.first);
          if (tenant == manifest.tenant_dirs.end()) return corrupt("blob tenant not in manifest");
          const auto digest = hex(ref->sha256);
          const auto path =
              join(join(join(join(dir, "blobs"), std::to_string(tenant - manifest.tenant_dirs.begin())),
                        digest.substr(0, 2)),
                   digest);
          auto file = fs.open(path, fs::OpenMode::kRead);
          if (!file) {
            if (file.error().code == Code::kNotFound) return corrupt("missing blob " + digest);
            return file.error();
          }
          const auto size = (*file)->size();
          if (!size) return size.error();
          if (*size != ref->length) return corrupt("blob length mismatch " + digest);
        }
      }
    }
  }
  return {};
}

Status remove_temporaries(fs::Fs& fs, const std::string& directory) {
  auto names = fs.list(directory);
  if (!names) return names.error();
  bool removed = false;
  for (const auto& name : *names) {
    if (!name.ends_with(".tmp")) continue;
    if (auto status = fs.unlink(join(directory, name)); !status.ok()) return status;
    removed = true;
  }
  return removed ? fs.sync_dir(directory) : Status{};
}

}

Result<RecoveredStore> recover_store(fs::Fs& fs, const std::string& dir,
                                     const RecoveryOptions& options) {
  if (auto status = fs.lock_exclusive(join(dir, "LOCK")); !status.ok()) {
    return std::unexpected(status);
  }
  auto manifest = Manifest::load(fs, dir);
  if (!manifest) {
    if (manifest.error().code == Code::kNotFound) {
      return make_error(Code::kCorruption, "missing manifest");
    }
    return std::unexpected(manifest.error());
  }
  if (!settings_equal(manifest->settings, options.settings)) {
    return make_error(Code::kInvalidArgument, "manifest replay settings do not match options");
  }

  Builder built;
  uint64_t cut = 0;
  const auto snapshot_path = join(dir, "snapshot");
  const auto has_snapshot = fs.exists(snapshot_path);
  if (!has_snapshot) return std::unexpected(has_snapshot.error());
  if (*has_snapshot) {
    auto file = fs.open(snapshot_path, fs::OpenMode::kRead);
    if (!file) return std::unexpected(file.error());
    const auto size = (*file)->size();
    if (!size) return std::unexpected(size.error());
    if (*size > std::numeric_limits<uint32_t>::max()) return make_error(Code::kCorruption, "snapshot too large");
    std::vector<std::byte> data(*size);
    for (uint64_t offset = 0; offset < data.size();) {
      const auto n = (*file)->read_at(offset, std::span(data).subspan(offset));
      if (!n) return std::unexpected(n.error());
      if (*n == 0 || *n > data.size() - offset) return make_error(Code::kCorruption, "short snapshot read");
      offset += *n;
    }
    const auto envelope = decode_snapshot_envelope(data);
    if (!envelope) return std::unexpected(envelope.error());
    constexpr auto max_bytes = std::numeric_limits<uint32_t>::max();
    const auto body = net::parse_strict(*envelope, {64, max_bytes, max_bytes});
    if (!body || body->kind() != Kind::kObject) {
      return make_error(Code::kCorruption, "invalid snapshot JSON");
    }
    if (auto status = load_snapshot(*body, *manifest, built, cut); !status.ok()) {
      return std::unexpected(status);
    }
  }

  const auto wal_dir = join(dir, "wal");
  auto replay = wal::for_each_record(
      fs, wal_dir, cut + 1, manifest->epoch, manifest->uuid, manifest->settings.max_record_bytes,
      [&](const wal::RecordHeader& header, std::string_view payload) {
        return replay_record(header, payload, options, *manifest, built);
      });
  if (!replay) return std::unexpected(replay.error());

  if (replay->torn_tail) {
    auto file = fs.open(replay->active_path, fs::OpenMode::kReadWrite);
    if (!file) return std::unexpected(file.error());
    if (auto status = (*file)->truncate(replay->truncate_at); !status.ok()) {
      return std::unexpected(status);
    }
    if (auto status = (*file)->sync_data(); !status.ok()) return std::unexpected(status);
    if (auto status = fs.sync_dir(wal_dir); !status.ok()) return std::unexpected(status);
  }

  if (auto status = verify_blobs(fs, dir, *manifest, built); !status.ok()) {
    return std::unexpected(status);
  }

  {
    auto file = fs.open(replay->active_path, fs::OpenMode::kReadWrite);
    if (!file) return std::unexpected(file.error());
    if (auto status = (*file)->sync_data(); !status.ok()) return std::unexpected(status);
  }
  if (auto status = fs.sync_dir(wal_dir); !status.ok()) return std::unexpected(status);
  if (auto status = fs.sync_dir(dir); !status.ok()) return std::unexpected(status);
  if (auto status = remove_temporaries(fs, dir); !status.ok()) return std::unexpected(status);
  if (auto status = remove_temporaries(fs, wal_dir); !status.ok()) return std::unexpected(status);

  auto header_file = fs.open(replay->active_path, fs::OpenMode::kRead);
  if (!header_file) return std::unexpected(header_file.error());
  std::array<std::byte, wal::kSegHeaderLen> header_bytes{};
  const auto count = (*header_file)->read_at(0, header_bytes);
  if (!count || *count != header_bytes.size()) return make_error(Code::kCorruption, "short WAL segment header");
  const auto header = wal::decode_segment_header(header_bytes);
  if (!header) return std::unexpected(header.error());

  const auto last = built.last_seq;
  const auto horizon = manifest->settings.retry_horizon;
  if (last > horizon) built.retries.expire_through(last - horizon);

  auto sessions = std::make_shared<SessionMap>(built.sessions.begin(), built.sessions.end());
  auto root = std::make_shared<Root>();
  root->sessions = std::move(sessions);
  root->retries = std::make_shared<const RetryTable>(std::move(built.retries));
  root->last_seq = last;

  RecoveredStore recovered;
  recovered.manifest = std::move(*manifest);
  recovered.root = std::move(root);
  recovered.tombstones.assign(built.tombstones.begin(), built.tombstones.end());
  std::erase_if(built.retry_list, [&](const auto& entry) {
    const auto seq = std::get<3>(entry).wal_seq;
    return !(seq != 0 && seq <= last && last - seq < horizon);
  });
  recovered.retries = std::move(built.retry_list);
  recovered.snapshot_cut = cut;
  recovered.active_header = *header;
  recovered.active_path = replay->active_path;
  recovered.active_end = replay->truncate_at;
  recovered.next_seq = last + 1;
  recovered.repaired_tail = replay->torn_tail;
  return recovered;
}

}
