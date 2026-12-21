// blob_store: durable tenant-local blob installation
// SPEC: spec.md#blob-store-and-gc
module;

#include <algorithm>
#include <openssl/evp.h>
#include <type_traits>

#include "vesta/storage/manifest.h"
#include "vesta/storage/root.h"

module vesta.storage.blob_store;

namespace vesta::storage {

namespace {

class WriteGate {
 public:
  WriteGate(const std::function<bool()>& open, const std::function<void()>& close)
      : open_(open), close_(close) {}

  template <class Operation>
  [[nodiscard]] auto run(Operation operation) const -> decltype(operation()) {
    if (!open_()) {
      auto status = make_status(Code::kUnavailable, "write path closed");
      if constexpr (std::is_same_v<decltype(operation()), Status>) {
        return status;
      } else {
        return std::unexpected(std::move(status));
      }
    }
    return operation();
  }

  template <class Operation>
  Status sync(Operation operation) const {
    return run([&] {
      auto status = operation();
      if (!status.ok()) close_();
      return status;
    });
  }

 private:
  const std::function<bool()>& open_;
  const std::function<void()>& close_;
};

class GatedFile final : public fs::File {
 public:
  GatedFile(std::unique_ptr<fs::File> file, WriteGate gate)
      : file_(std::move(file)), gate_(gate) {}

  Result<size_t> write_at(uint64_t offset, std::span<const std::byte> data) override {
    return gate_.run([&] { return file_->write_at(offset, data); });
  }

  Result<size_t> read_at(uint64_t offset, std::span<std::byte> data) override {
    return file_->read_at(offset, data);
  }

  Status sync_data() override { return gate_.sync([&] { return file_->sync_data(); }); }
  Status sync_all() override { return gate_.sync([&] { return file_->sync_all(); }); }
  Result<uint64_t> size() override { return file_->size(); }
  Status truncate(uint64_t size) override {
    return gate_.run([&] { return file_->truncate(size); });
  }

 private:
  std::unique_ptr<fs::File> file_;
  WriteGate gate_;
};

class GatedFs final : public fs::Fs {
 public:
  GatedFs(fs::Fs& fs, WriteGate gate) : fs_(fs), gate_(gate) {}

  Result<std::unique_ptr<fs::File>> open(const std::string& path, fs::OpenMode mode) override {
    if (mode == fs::OpenMode::kRead) return fs_.open(path, mode);
    auto file = gate_.run([&] { return fs_.open(path, mode); });
    if (!file) return std::unexpected(file.error());
    return std::make_unique<GatedFile>(std::move(*file), gate_);
  }

  Status (rename)(const std::string& from, const std::string& to) override {
    return gate_.run([&] { return fs_.rename(from, to); });
  }
  Status (unlink)(const std::string& path) override {
    return gate_.run([&] { return fs_.unlink(path); });
  }
  Status sync_dir(const std::string& path) override {
    return gate_.sync([&] { return fs_.sync_dir(path); });
  }
  Status mkdir(const std::string& path) override {
    return gate_.run([&] { return fs_.mkdir(path); });
  }
  Result<std::vector<std::string>> list(const std::string& path) override {
    return fs_.list(path);
  }
  Result<bool> exists(const std::string& path) override { return fs_.exists(path); }
  Status lock_exclusive(const std::string& path) override {
    return gate_.run([&] { return fs_.lock_exclusive(path); });
  }

 private:
  fs::Fs& fs_;
  WriteGate gate_;
};

}

std::string BlobStore::hex(const std::array<std::byte, 32>& digest) {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string name;
  name.reserve(64);
  for (auto byte : digest) {
    const auto value = std::to_integer<unsigned>(byte);
    name += digits[value >> 4];
    name += digits[value & 15];
  }
  return name;
}

Status BlobStore::sync_dir(const std::string& path) {
  return mutate([&] {
    auto status = fs_.sync_dir(path);
    if (!status.ok()) close_write_path_();
    return status;
  });
}

Status BlobStore::ensure_dir(const std::string& parent, const std::string& name) {
  const auto path = parent + "/" + name;
  if (durable_dirs_.contains(path)) return {};
  auto exists = fs_.exists(path);
  if (!exists) return exists.error();
  if (!*exists) {
    auto status = mutate([&] { return fs_.mkdir(path); });
    if (!status.ok()) return status;
  }
  auto status = sync_dir(parent);
  if (status.ok()) durable_dirs_.insert(path);
  return status;
}

Result<uint64_t> BlobStore::tenant_dir(const std::string& tenant) {
  const auto found = std::ranges::find(manifest_.tenant_dirs, tenant);
  const uint64_t id = found - manifest_.tenant_dirs.begin();
  if (found != manifest_.tenant_dirs.end()) return id;
  auto next = manifest_;
  next.tenant_dirs.push_back(tenant);
  GatedFs gated(fs_, {write_path_open_, close_write_path_});
  auto status = publish_(gated, dir_, next);
  if (!status.ok()) return std::unexpected(status);
  manifest_ = std::move(next);
  return id;
}

Status BlobStore::install(const std::string& dir, const std::string& name,
                          std::span<const std::byte> bytes) {
  const auto final = dir + "/" + name;
  auto exists = fs_.exists(final);
  if (!exists) return exists.error();
  if (*exists) {
    auto existing = fs_.open(final, fs::OpenMode::kRead);
    if (!existing) return existing.error();
    auto size = (*existing)->size();
    if (!size) return size.error();
    if (*size == bytes.size()) return sync_dir(dir);
  }

  const auto tmp = final + ".tmp";
  auto stale = fs_.exists(tmp);
  if (!stale) return stale.error();
  if (*stale) {
    auto status = mutate([&] { return fs_.unlink(tmp); });
    if (!status.ok()) return status;
  }
  first_seen_.erase(tmp);
  GatedFs gated(fs_, {write_path_open_, close_write_path_});
  auto file = gated.open(tmp, fs::OpenMode::kCreateExcl);
  if (!file) return file.error();
  auto status = fs::write_all(**file, 0, bytes);
  if (!status.ok()) return status;
  status = (*file)->sync_all();
  if (!status.ok()) return status;
  file->reset();
  status = gated.rename(tmp, final);
  if (!status.ok()) return status;
  status = sync_dir(dir);
  if (status.ok()) first_seen_.erase(final);
  return status;
}

Result<session::BlobRef> BlobStore::stage(uint64_t commit, const std::string& tenant,
                                        std::span<const std::byte> bytes) {
  session::BlobRef ref{.length = bytes.size()};
  size_t digest_size = 0;
  if (EVP_Q_digest(nullptr, "SHA256", nullptr, bytes.data(), bytes.size(),
                   reinterpret_cast<unsigned char*>(ref.sha256.data()), &digest_size) != 1 ||
      digest_size != ref.sha256.size()) {
    return make_error(Code::kIoError, "SHA-256 failed");
  }

  std::lock_guard lock(gate_);
  const auto inflight = commits_.find(commit);
  if (inflight == commits_.end()) return make_error(Code::kInvalidArgument, "unknown commit");
  if (!write_path_open_()) return make_error(Code::kUnavailable, "write path closed");
  inflight->second.refs.insert({tenant, ref.sha256});

  auto id = tenant_dir(tenant);
  if (!id) return std::unexpected(id.error());
  const auto tenant_name = std::to_string(*id);
  const auto blobs = dir_ + "/blobs";
  const auto tenant_path = blobs + "/" + tenant_name;
  const auto name = hex(ref.sha256);
  const auto prefix = name.substr(0, 2);

  auto status = ensure_dir(dir_, "blobs");
  if (status.ok()) status = ensure_dir(blobs, tenant_name);
  if (status.ok()) status = ensure_dir(tenant_path, prefix);
  if (status.ok()) status = install(tenant_path + "/" + prefix, name, bytes);
  if (!status.ok()) return std::unexpected(status);
  return ref;
}


Result<std::string> BlobStore::read(const std::string& tenant,
                                    const std::array<std::byte, 32>& digest, uint64_t length) {
  uint64_t token = 0;
  uint64_t id = 0;
  {
    std::lock_guard lock(gate_);
    const auto found = std::ranges::find(manifest_.tenant_dirs, tenant);
    if (found == manifest_.tenant_dirs.end()) {
      return make_error(Code::kCorruption, "blob tenant directory missing");
    }
    id = static_cast<uint64_t>(found - manifest_.tenant_dirs.begin());
    token = ++next_token_;
    pins_.emplace(token, References{Identity{tenant, digest}});
  }
  struct Unpin {
    BlobStore& store;
    uint64_t token;
    ~Unpin() { store.unpin(token); }
  } unpin{*this, token};

  const auto name = hex(digest);
  const auto path = dir_ + "/blobs/" + std::to_string(id) + "/" + name.substr(0, 2) + "/" + name;
  auto exists = fs_.exists(path);
  if (!exists) return std::unexpected(exists.error());
  if (!*exists) return make_error(Code::kCorruption, "blob missing");
  auto file = fs_.open(path, fs::OpenMode::kRead);
  if (!file) return std::unexpected(file.error());
  auto size = (*file)->size();
  if (!size) return std::unexpected(size.error());
  if (*size != length) return make_error(Code::kCorruption, "blob length mismatch");

  std::string out(length, '\0');
  uint64_t done = 0;
  while (done < length) {
    auto n = (*file)->read_at(done, std::as_writable_bytes(std::span(out).subspan(done)));
    if (!n) return std::unexpected(n.error());
    if (*n == 0) return make_error(Code::kCorruption, "blob truncated");
    done += *n;
  }

  std::array<std::byte, 32> actual{};
  size_t digest_size = 0;
  if (EVP_Q_digest(nullptr, "SHA256", nullptr, out.data(), out.size(),
                   reinterpret_cast<unsigned char*>(actual.data()), &digest_size) != 1 ||
      digest_size != actual.size()) {
    return make_error(Code::kIoError, "SHA-256 failed");
  }
  if (actual != digest) return make_error(Code::kCorruption, "blob hash mismatch");
  return out;
}

}
