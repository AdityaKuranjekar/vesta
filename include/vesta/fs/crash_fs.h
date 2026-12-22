// crash_fs: in-memory Fs that models volatile versus durable bytes and directory entries
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "vesta/fs/fs.h"

namespace vesta::fs {

enum class FaultKind : uint8_t {
  kShortWrite,
  kWriteEio,
  kSyncEio,
  kEnospc,
  kDirSyncEio,
  kStallSync
};

enum class CrashMode : uint8_t { kPrefix, kZeroTail, kRandomSubsetPages };

struct CrashPoint : std::exception {
  [[nodiscard]] const char* what() const noexcept override { return "crash point"; }
};

class CrashFs final : public Fs {
 public:
  explicit CrashFs(uint64_t seed);
  ~CrashFs() override;
  CrashFs(const CrashFs&) = delete;
  CrashFs& operator=(const CrashFs&) = delete;
  CrashFs(CrashFs&&) = delete;
  CrashFs& operator=(CrashFs&&) = delete;

  void crash(CrashMode mode = CrashMode::kPrefix);
  void arm_crash_at(uint64_t op_index);
  void disarm_crash();
  void inject(FaultKind kind, uint64_t op_index);
  void set_sync_gate(std::function<void()> gate);
  [[nodiscard]] uint64_t op_count() const;
  [[nodiscard]] std::vector<std::string> trace() const;
  void clear_trace();
  [[nodiscard]] Result<std::vector<std::byte>> durable_bytes(const std::string& path) const;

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
