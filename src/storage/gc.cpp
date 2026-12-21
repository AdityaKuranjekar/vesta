// gc: monotonic mark-and-sweep with WAL and commit roots
// SPEC: spec.md#blob-store-and-gc
module;

#include <algorithm>
#include <type_traits>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <set>

#include "vesta/storage/manifest.h"
#include "vesta/storage/root.h"

export module vesta.storage.blob_store;

namespace vesta::storage {

export class BlobStore {
 public:
  using Time = std::chrono::steady_clock::time_point;
  using Duration = Time::duration;
  using ManifestPublisher = decltype(&Manifest::publish);

  struct Identity {
    std::string tenant;
    std::array<std::byte, 32> digest;
    auto operator<=>(const Identity&) const = default;
  };
  using References = std::set<Identity>;

  BlobStore(fs::Fs& fs, std::string dir, Manifest& manifest, Duration grace,
            std::function<Time()> now, std::function<bool()> write_path_open,
            std::function<void()> close_write_path, ManifestPublisher publish = Manifest::publish)
      : fs_(fs), dir_(std::move(dir)), manifest_(manifest), grace_(grace), now_(std::move(now)),
        write_path_open_(std::move(write_path_open)), close_write_path_(std::move(close_write_path)),
        publish_(publish) {}

  [[nodiscard]] uint64_t begin_commit();
  [[nodiscard]] Result<session::BlobRef> stage(uint64_t commit, const std::string& tenant,
                                               std::span<const std::byte> bytes);
  [[nodiscard]] Result<std::string> read(const std::string& tenant,
                                         const std::array<std::byte, 32>& digest,
                                         uint64_t length);
  void abort_commit(uint64_t commit);
  void publish_commit(uint64_t commit, uint64_t segment, const Root& root);
  void retain_segment(uint64_t segment, const References& refs);
  void publish_snapshot(uint64_t covered_segment, const Root& root);
  [[nodiscard]] uint64_t pin(References refs);
  void unpin(uint64_t pin);
  [[nodiscard]] Status sweep();

 private:
  struct Commit {
    Time start;
    References refs;
  };

  template <class Fn>
  auto mutate(Fn&& fn) -> decltype(fn()) {
    if (!write_path_open_()) {
      auto status = make_status(Code::kUnavailable, "write path closed");
      if constexpr (std::is_same_v<decltype(fn()), Status>) {
        return status;
      } else {
        return std::unexpected(std::move(status));
      }
    }
    return fn();
  }

  [[nodiscard]] Status sync_dir(const std::string& path);
  [[nodiscard]] Status ensure_dir(const std::string& parent, const std::string& name);
  [[nodiscard]] Result<uint64_t> tenant_dir(const std::string& tenant);
  [[nodiscard]] Status install(const std::string& dir, const std::string& name,
                               std::span<const std::byte> bytes);
  static std::string hex(const std::array<std::byte, 32>& digest);
  static References references(const Root& root);

  fs::Fs& fs_;
  const std::string dir_;
  Manifest& manifest_;
  const Duration grace_;
  const std::function<Time()> now_;
  const std::function<bool()> write_path_open_;
  const std::function<void()> close_write_path_;
  const ManifestPublisher publish_;
  std::mutex gate_;
  uint64_t next_token_ = 0;
  std::map<uint64_t, Commit> commits_;
  std::map<uint64_t, References> pins_;
  std::map<uint64_t, References> segments_;
  References live_;
  References snapshot_;
  std::set<std::string> durable_dirs_;
  std::map<std::string, Time> first_seen_;
};

namespace {

bool lowercase_hex(std::string_view name, size_t length) {
  return name.size() == length && name.find_first_not_of("0123456789abcdef") == name.npos;
}

}

BlobStore::References BlobStore::references(const Root& root) {
  References refs;
  if (!root.sessions) return refs;
  for (const auto& [key, session] : *root.sessions) {
    for (const auto& version : session->versions) {
      for (const auto& entry : version->state) {
        for (const auto& item : entry.second) {
          if (const auto* ref = std::get_if<session::BlobRef>(&item.v)) {
            refs.insert({key.first, ref->sha256});
          }
        }
      }
    }
  }
  return refs;
}

uint64_t BlobStore::begin_commit() {
  std::lock_guard lock(gate_);
  const auto token = ++next_token_;
  commits_.emplace(token, Commit{now_(), {}});
  return token;
}

void BlobStore::abort_commit(uint64_t commit) {
  std::lock_guard lock(gate_);
  commits_.erase(commit);
}

void BlobStore::publish_commit(uint64_t commit, uint64_t segment, const Root& root) {
  auto refs = references(root);
  std::lock_guard lock(gate_);
  segments_[segment].merge(commits_.at(commit).refs);
  live_ = std::move(refs);
  commits_.erase(commit);
}

void BlobStore::retain_segment(uint64_t segment, const References& refs) {
  std::lock_guard lock(gate_);
  segments_[segment].insert(refs.begin(), refs.end());
}

void BlobStore::publish_snapshot(uint64_t covered_segment, const Root& root) {
  auto refs = references(root);
  std::lock_guard lock(gate_);
  snapshot_ = std::move(refs);
  segments_.erase(segments_.begin(), segments_.upper_bound(covered_segment));
}

uint64_t BlobStore::pin(References refs) {
  std::lock_guard lock(gate_);
  const auto token = ++next_token_;
  pins_.emplace(token, std::move(refs));
  return token;
}

void BlobStore::unpin(uint64_t pin) {
  std::lock_guard lock(gate_);
  pins_.erase(pin);
}

Status BlobStore::sweep() {
  std::lock_guard lock(gate_);
  if (!write_path_open_()) return make_status(Code::kUnavailable, "write path closed");

  const auto now = now_();
  auto cutoff = now;
  std::set<std::pair<std::string, std::string>> marked;
  const auto mark = [&](const References& refs) {
    for (const auto& ref : refs) marked.emplace(ref.tenant, hex(ref.digest));
  };
  mark(live_);
  mark(snapshot_);
  for (const auto& entry : segments_) mark(entry.second);
  for (const auto& entry : pins_) mark(entry.second);
  for (const auto& entry : commits_) {
    cutoff = std::min(cutoff, entry.second.start);
    mark(entry.second.refs);
  }

  for (size_t id = 0; id < manifest_.tenant_dirs.size(); ++id) {
    const auto tenant_path = dir_ + "/blobs/" + std::to_string(id);
    auto exists = fs_.exists(tenant_path);
    if (!exists) return exists.error();
    if (!*exists) continue;
    auto prefixes = fs_.list(tenant_path);
    if (!prefixes) return prefixes.error();
    for (const auto& prefix : *prefixes) {
      if (!lowercase_hex(prefix, 2)) continue;
      const auto dir = tenant_path + "/" + prefix;
      auto files = fs_.list(dir);
      if (!files) return files.error();
      for (const auto& name : *files) {
        auto digest = std::string_view(name);
        const bool temporary = digest.ends_with(".tmp");
        if (temporary) digest.remove_suffix(4);
        if (!lowercase_hex(digest, 64) || !digest.starts_with(prefix)) continue;
        const auto path = dir + "/" + name;
        auto seen = first_seen_.try_emplace(path, now).first;
        if (!temporary && marked.contains({manifest_.tenant_dirs[id], name})) continue;
        if (seen->second >= cutoff || cutoff - seen->second <= grace_) continue;

        auto status = mutate([&] { return fs_.unlink(path); });
        if (!status.ok()) return status;
        status = sync_dir(dir);
        if (!status.ok()) return status;
        first_seen_.erase(seen);
      }
    }
  }
  return {};
}

}
