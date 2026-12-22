// delayed_fs: Fs wrapper whose reads cost seek_ms plus bytes over bandwidth
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "vesta/fs/fs.h"

namespace vesta::fs {

struct DelayModel {
  double seek_ms = 0.0;
  double bw_bytes_per_ms = 1.0;
};

class DelayedFs final : public Fs {
 public:
  using Sleeper = std::function<void(int64_t micros)>;
  DelayedFs(Fs& inner, DelayModel model, Sleeper sleeper);
  ~DelayedFs() override;
  DelayedFs(const DelayedFs&) = delete;
  DelayedFs& operator=(const DelayedFs&) = delete;
  DelayedFs(DelayedFs&&) = delete;
  DelayedFs& operator=(DelayedFs&&) = delete;

  [[nodiscard]] Result<std::unique_ptr<File>> open(const std::string& path, OpenMode mode) override;
  [[nodiscard]] Status rename(const std::string& from, const std::string& target) override;
  [[nodiscard]] Status unlink(const std::string& path) override;
  [[nodiscard]] Status sync_dir(const std::string& dir) override;
  [[nodiscard]] Status mkdir(const std::string& path) override;
  [[nodiscard]] Result<std::vector<std::string>> list(const std::string& dir) override;
  [[nodiscard]] Result<bool> exists(const std::string& path) override;
  [[nodiscard]] Status lock_exclusive(const std::string& lockfile) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace vesta::fs
