// snapshot: streaming v1 snapshot writer and WAL cut ordering
// SPEC: spec.md#snapshot-and-recovery
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <limits>
#include <mutex>
#include <tuple>

#include "crc32c/crc32c.h"
#include "vesta/net/json.h"
#include "vesta/storage/manifest.h"
#include "vesta/storage/root.h"
#include "vesta/wal/segment_writer.h"

namespace vesta::storage {

using SnapshotRetry = std::tuple<std::string, OpId, Fingerprint, session::MutationResult>;

namespace {

struct WriteGate {
  std::function<bool()> write_path_open;
  std::function<void()> close_write_path;
};

struct SnapshotCut {
  std::shared_ptr<const Root> root;
  std::array<std::byte, 16> uuid;
  uint64_t epoch;
  ManifestSettings settings;
  std::span<const Key> tombstones;
  std::span<const SnapshotRetry> retries;
};

inline Status write_path_closed() { return make_status(Code::kUnavailable, "write path closed"); }

class GatedFile final : public fs::File {
 public:
  GatedFile(std::unique_ptr<fs::File> file, WriteGate gate)
      : file_(std::move(file)), gate_(std::move(gate)) {}

  Result<size_t> write_at(uint64_t off, std::span<const std::byte> bytes) override {
    if (!gate_.write_path_open()) return std::unexpected(write_path_closed());
    return file_->write_at(off, bytes);
  }

  Result<size_t> read_at(uint64_t off, std::span<std::byte> bytes) override {
    return file_->read_at(off, bytes);
  }

  Status sync_data() override { return sync(&fs::File::sync_data); }
  Status sync_all() override { return sync(&fs::File::sync_all); }
  Result<uint64_t> size() override { return file_->size(); }

  Status truncate(uint64_t size) override {
    if (!gate_.write_path_open()) return write_path_closed();
    return file_->truncate(size);
  }

 private:
  Status sync(Status (fs::File::*method)()) {
    if (!gate_.write_path_open()) return write_path_closed();
    auto status = ((*file_).*method)();
    if (!status.ok()) gate_.close_write_path();
    return status;
  }

  std::unique_ptr<fs::File> file_;
  WriteGate gate_;
};

class GatedFs final : public fs::Fs {
 public:
  GatedFs(fs::Fs& fs, const WriteGate& gate) : fs_(fs), gate_(gate) {}

  Result<std::unique_ptr<fs::File>> open(const std::string& path, fs::OpenMode mode) override {
    if (mode == fs::OpenMode::kRead) return fs_.open(path, mode);
    if (!gate_.write_path_open()) return std::unexpected(write_path_closed());
    auto file = fs_.open(path, mode);
    if (!file) return std::unexpected(file.error());
    return std::make_unique<GatedFile>(std::move(*file), gate_);
  }

  Status(rename)(const std::string& from, const std::string& to) override {
    if (!gate_.write_path_open()) return write_path_closed();
    return fs_.rename(from, to);
  }

  Status(unlink)(const std::string& path) override {
    if (!gate_.write_path_open()) return write_path_closed();
    return fs_.unlink(path);
  }

  Status sync_dir(const std::string& dir) override {
    if (!gate_.write_path_open()) return write_path_closed();
    auto status = fs_.sync_dir(dir);
    if (!status.ok()) gate_.close_write_path();
    return status;
  }

  Status mkdir(const std::string& path) override {
    if (!gate_.write_path_open()) return write_path_closed();
    return fs_.mkdir(path);
  }

  Result<std::vector<std::string>> list(const std::string& dir) override { return fs_.list(dir); }
  Result<bool> exists(const std::string& path) override { return fs_.exists(path); }

  Status lock_exclusive(const std::string& path) override {
    if (!gate_.write_path_open()) return write_path_closed();
    return fs_.lock_exclusive(path);
  }

 private:
  fs::Fs& fs_;
  const WriteGate& gate_;
};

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

bool retry_retained(uint64_t entry_seq, uint64_t cut_seq, uint64_t horizon) {
  return entry_seq != 0 && entry_seq <= cut_seq && cut_seq - entry_seq < horizon;
}

constexpr std::string_view kMagic = "VESTASNP";
constexpr size_t kHeader = 18;
constexpr size_t kTrailer = 4;

std::span<const std::byte> bytes(std::string_view value) { return std::as_bytes(std::span(value)); }

using net::json_quote;

class Body {
 public:
  using Emit = std::function<Status(std::string_view)>;

  explicit Body(const Emit& emit) : emit_(emit) {}

  void add(std::string_view text) {
    if (status.ok()) status = emit_(text);
  }

  void version(const session::Version& version) {
    constexpr std::array names{"IDLE", "RUNNING", "WAITING_TOOL", "COMPLETE"};
    const auto lifecycle = static_cast<size_t>(version.lifecycle);
    if (lifecycle >= names.size()) {
      status = make_status(Code::kInvalidArgument, "invalid snapshot lifecycle");
      return;
    }
    add(R"({"version":)" + decimal(version.version) + R"(,"lifecycle":)" +
        json_quote(names[lifecycle]) + R"(,"updated_at":)" + std::to_string(version.updated_at_ms));
    if (version.expected_resume_at_ms) {
      add(R"(,"expected_resume_at":)" + std::to_string(*version.expected_resume_at_ms));
    }
    add(R"(,"state":{)");
    bool first_key = true;
    for (const auto& [key, items] : version.state) {
      comma(first_key);
      add(json_quote(key) + ":[");
      bool first_item = true;
      for (const auto& item : items) {
        if (!status.ok()) return;
        comma(first_item);
        if (const auto* data = std::get_if<std::string>(&item.v)) {
          add(R"({"inline":")" + net::base64_encode(bytes(*data)) + "\"}");
        } else {
          const auto& blob = std::get<session::BlobRef>(item.v);
          add(R"({"blob":")" + hex(blob.sha256) + R"(","length":)" + decimal(blob.length) + "}");
        }
      }
      add("]");
    }
    add("}}");
  }

  void key(const Key& key) {
    add(R"({"tenant":)" + json_quote(key.first) + R"(,"session":)" + json_quote(key.second));
  }

  void comma(bool& first) {
    if (!first) add(",");
    first = false;
  }

  Status status;

 private:
  const Emit& emit_;
};

Status emit_body(const SnapshotCut& cut, const Body::Emit& emit) {
  Body body(emit);
  body.add(R"({"store_uuid":")" + hex(cut.uuid) + R"(","cut_seq":)" + decimal(cut.root->last_seq) +
           R"(,"epoch":)" + decimal(cut.epoch) + R"(,"replay_settings":{"k":)" +
           decimal(cut.settings.keep_versions) + R"(,"retry_horizon":)" +
           decimal(cut.settings.retry_horizon) + R"(,"segment_max_bytes":)" +
           decimal(cut.settings.segment_max_bytes) + R"(,"max_record_bytes":)" +
           decimal(cut.settings.max_record_bytes) + R"(,"blob_inline_threshold":)" +
           decimal(cut.settings.blob_inline_threshold) + R"(},"sessions":[)");
  bool first = true;
  if (cut.root->sessions) {
    for (const auto& [key, state] : *cut.root->sessions) {
      if (!body.status.ok()) return body.status;
      body.comma(first);
      body.key(key);
      body.add(R"(,"versions":[)");
      bool first_version = true;
      for (const auto& version : state->versions) {
        if (!body.status.ok()) return body.status;
        body.comma(first_version);
        body.version(*version);
      }
      body.add(R"(],"checkpoints":{)");
      bool first_checkpoint = true;
      for (const auto& [name, version] : state->checkpoints) {
        body.comma(first_checkpoint);
        body.add(json_quote(name) + ":" + decimal(version));
      }
      body.add("}}");
    }
  }
  body.add(R"(],"tombstones":[)");
  first = true;
  for (const auto& key : cut.tombstones) {
    if (!body.status.ok()) return body.status;
    body.comma(first);
    body.key(key);
    body.add("}");
  }
  body.add(R"(],"retries":[)");
  first = true;
  for (const auto& [tenant, op_id, fingerprint, result] : cut.retries) {
    if (!body.status.ok()) return body.status;
    if (!retry_retained(result.wal_seq, cut.root->last_seq, cut.settings.retry_horizon)) continue;
    body.comma(first);
    body.add(R"({"tenant":)" + json_quote(tenant) + R"(,"op_id":")" + hex(op_id) +
             R"(","fingerprint":")" + hex(fingerprint) + R"(","version":)" +
             decimal(result.version) + R"(,"wal_seq":)" + decimal(result.wal_seq) + "}");
  }
  body.add("]}");
  return body.status;
}

uint64_t segment_start(std::string_view name) {
  if (!name.ends_with(".wal")) return 0;
  name.remove_suffix(4);
  if (name.empty() || name.front() == '0') return 0;
  uint64_t start = 0;
  const auto end = name.data() + name.size();
  const auto [ptr, error] = std::from_chars(name.data(), end, start);
  return error == std::errc{} && ptr == end ? start : 0;
}

}

Status guarded_metadata_write(fs::Fs& fs, const std::function<bool()>& write_path_open,
                              const std::function<void()>& close_write_path,
                              const std::function<Status(fs::Fs&)>& publish) {
  if (!write_path_open()) return write_path_closed();
  const WriteGate gate{write_path_open, close_write_path};
  GatedFs guarded(fs, gate);
  return publish(guarded);
}

Result<std::string_view> decode_snapshot_envelope(std::span<const std::byte> data) {
  if (data.size() < kHeader + kTrailer || !std::ranges::equal(data.first(8), bytes(kMagic)) ||
      get_le<uint16_t>(data.subspan(8, 2)) != 1 ||
      get_le<uint64_t>(data.subspan(10, 8)) != data.size() - kHeader - kTrailer ||
      get_le<uint32_t>(data.last(kTrailer)) != wal::crc32c(data.first(data.size() - kTrailer))) {
    return make_error(Code::kCorruption, "invalid snapshot envelope");
  }
  return std::string_view(reinterpret_cast<const char*>(data.data() + kHeader),
                          data.size() - kHeader - kTrailer);
}

Status rotate_snapshot_boundary(fs::Fs& fs, const std::string& wal_dir, wal::SegmentWriter& active,
                                uint64_t cut, const std::function<bool()>& write_path_open,
                                const std::function<void()>& close_write_path) {
  const auto header = active.header();
  if (cut >= std::numeric_limits<uint64_t>::max() - 1 || active.next_seq() != cut + 1) {
    return make_status(Code::kInvalidArgument, "invalid snapshot cut");
  }
  const WriteGate gate{write_path_open, close_write_path};
  if (!gate.write_path_open()) return write_path_closed();
  if (header.first_seq == active.next_seq() && !active.sealed()) return {};
  if (const auto status = active.seal(); !status.ok()) {
    gate.close_write_path();
    return status;
  }
  GatedFs guarded(fs, gate);
  auto next =
      wal::SegmentWriter::create(guarded, wal_dir, {header.store_uuid, cut + 1, header.epoch});
  if (!next) {
    if (gate.write_path_open()) gate.close_write_path();
    return next.error();
  }
  active = std::move(*next);
  return {};
}

Status publish_snapshot(fs::Fs& fs, const std::string& dir, std::shared_ptr<const Root> root,
                        const Manifest& manifest, std::span<const Key> tombstones,
                        std::span<const SnapshotRetry> retries,
                        const std::function<bool()>& write_path_open,
                        const std::function<void()>& close_write_path) {
  static std::mutex publisher;
  const std::lock_guard lock(publisher);
  const SnapshotCut cut{std::move(root),   manifest.uuid, manifest.epoch,
                        manifest.settings, tombstones,    retries};
  const WriteGate gate{write_path_open, close_write_path};
  if (!cut.root || cut.epoch == 0 ||
      cut.root->last_seq >= std::numeric_limits<uint64_t>::max() - 1) {
    return make_status(Code::kInvalidArgument, "invalid snapshot cut");
  }
  if (!gate.write_path_open()) return write_path_closed();
  uint64_t length = 0;
  auto status = emit_body(cut, [&](std::string_view part) -> Status {
    if (part.size() > std::numeric_limits<uint64_t>::max() - kHeader - kTrailer - length) {
      return make_status(Code::kLimitExceeded, "snapshot too large");
    }
    length += part.size();
    return {};
  });
  if (!status.ok()) return status;

  GatedFs guarded(fs, gate);
  const auto target = path_join(dir, "snapshot");
  const auto tmp = target + ".tmp";
  const auto stale = guarded.exists(tmp);
  if (!stale) return stale.error();
  if (*stale) {
    if (auto removed = guarded.unlink(tmp); !removed.ok()) return removed;
  }
  auto file = guarded.open(tmp, fs::OpenMode::kCreateExcl);
  if (!file) return file.error();

  std::array<std::byte, kHeader> header{};
  std::ranges::copy(bytes(kMagic), header.begin());
  put_le<uint16_t>(std::span(header).subspan(8, 2), 1);
  put_le(std::span(header).subspan(10), length);
  status = fs::write_all(**file, 0, header);
  if (!status.ok()) return status;

  uint64_t offset = kHeader;
  uint32_t crc = wal::crc32c(header);
  std::array<char, 16384> buffer{};
  size_t buffered = 0;
  const auto flush = [&]() -> Status {
    const std::string_view part(buffer.data(), buffered);
    auto written = fs::write_all(**file, offset, bytes(part));
    if (!written.ok()) return written;
    crc = ::crc32c::Extend(crc, reinterpret_cast<const uint8_t*>(part.data()), part.size());
    offset += part.size();
    buffered = 0;
    return {};
  };
  status = emit_body(cut, [&](std::string_view part) -> Status {
    while (!part.empty()) {
      const size_t count = std::min(part.size(), buffer.size() - buffered);
      std::ranges::copy(part.substr(0, count), buffer.begin() + buffered);
      buffered += count;
      part.remove_prefix(count);
      if (buffered == buffer.size()) {
        if (auto written = flush(); !written.ok()) return written;
      }
    }
    return {};
  });
  if (!status.ok()) return status;
  if (auto written = flush(); !written.ok()) return written;

  std::array<std::byte, kTrailer> checksum{};
  put_le(std::span(checksum), crc);
  if (auto written = fs::write_all(**file, offset, checksum); !written.ok()) return written;
  if (auto synced = (*file)->sync_all(); !synced.ok()) return synced;
  file->reset();
  if (auto renamed = guarded.rename(tmp, target); !renamed.ok()) return renamed;
  return guarded.sync_dir(dir);
}

Status reclaim_snapshot_wal(fs::Fs& fs, const std::string& wal_dir, uint64_t durable_cut,
                            uint64_t retain_from, const std::function<bool()>& write_path_open,
                            const std::function<void()>& close_write_path) {
  const WriteGate gate{write_path_open, close_write_path};
  if (!gate.write_path_open()) return write_path_closed();
  if (durable_cut == std::numeric_limits<uint64_t>::max()) {
    return make_status(Code::kInvalidArgument, "invalid WAL reclamation cut");
  }
  auto entries = fs.list(wal_dir);
  if (!entries) return entries.error();
  std::vector<uint64_t> starts;
  for (const auto& name : *entries) {
    if (const auto seq = segment_start(name); seq != 0) starts.push_back(seq);
  }
  std::ranges::sort(starts);
  if (!std::ranges::binary_search(starts, durable_cut + 1)) {
    return make_status(Code::kCorruption, "missing snapshot WAL boundary");
  }
  GatedFs guarded(fs, gate);
  for (size_t i = 1; i < starts.size() && starts[i] <= std::min(durable_cut + 1, retain_from);
       ++i) {
    auto status = guarded.unlink(path_join(wal_dir, std::to_string(starts[i - 1]) + ".wal"));
    if (!status.ok()) return status;
  }
  return guarded.sync_dir(wal_dir);
}

}
