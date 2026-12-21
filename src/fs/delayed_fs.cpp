// delayed_fs: Fs wrapper charging seek_ms plus bytes over bandwidth per read
#include "vesta/fs/delayed_fs.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace vesta::fs {
namespace {

int64_t cost_micros(const DelayModel& model, size_t bytes) {
  double ms = model.seek_ms;
  if (model.bw_bytes_per_ms > 0.0) {
    ms += static_cast<double>(bytes) / model.bw_bytes_per_ms;
  }
  if (!(ms > 0.0)) {
    return 0;
  }
  return static_cast<int64_t>(std::llround(ms * 1000.0));
}

class DelayedFile final : public File {
 public:
  DelayedFile(std::unique_ptr<File> inner, DelayModel model, DelayedFs::Sleeper sleeper)
      : inner_(std::move(inner)), model_(model), sleeper_(std::move(sleeper)) {}

  Result<size_t> write_at(uint64_t off, std::span<const std::byte> data) override {
    return inner_->write_at(off, data);
  }
  Result<size_t> read_at(uint64_t off, std::span<std::byte> out) override {
    auto got = inner_->read_at(off, out);
    if (!got) {
      return got;
    }
    const int64_t micros = cost_micros(model_, *got);
    if (micros > 0 && sleeper_) {
      sleeper_(micros);
    }
    return got;
  }
  Status sync_data() override { return inner_->sync_data(); }
  Status sync_all() override { return inner_->sync_all(); }
  Result<uint64_t> size() override { return inner_->size(); }
  Status truncate(uint64_t size) override { return inner_->truncate(size); }

 private:
  std::unique_ptr<File> inner_;
  DelayModel model_;
  DelayedFs::Sleeper sleeper_;
};

}

struct DelayedFs::Impl {
  Fs& inner;
  DelayModel model;
  Sleeper sleeper;
};

DelayedFs::DelayedFs(Fs& inner, DelayModel model, Sleeper sleeper)
    : impl_(std::make_unique<Impl>(Impl{inner, model, std::move(sleeper)})) {}
DelayedFs::~DelayedFs() = default;

Result<std::unique_ptr<File>> DelayedFs::open(const std::string& path, OpenMode mode) {
  auto file = impl_->inner.open(path, mode);
  if (!file) {
    return std::unexpected(file.error());
  }
  std::unique_ptr<File> wrapped =
      std::make_unique<DelayedFile>(std::move(*file), impl_->model, impl_->sleeper);
  return wrapped;
}
Status DelayedFs::rename(const std::string& from, const std::string& to) {
  return impl_->inner.rename(from, to);
}
Status DelayedFs::unlink(const std::string& path) { return impl_->inner.unlink(path); }
Status DelayedFs::sync_dir(const std::string& dir) { return impl_->inner.sync_dir(dir); }
Status DelayedFs::mkdir(const std::string& path) { return impl_->inner.mkdir(path); }
Result<std::vector<std::string>> DelayedFs::list(const std::string& dir) {
  return impl_->inner.list(dir);
}
Result<bool> DelayedFs::exists(const std::string& path) { return impl_->inner.exists(path); }
Status DelayedFs::lock_exclusive(const std::string& lockfile) {
  return impl_->inner.lock_exclusive(lockfile);
}

}
