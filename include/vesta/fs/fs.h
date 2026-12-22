// fs: the only persistence seam
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "vesta/common/status.h"

namespace vesta::fs {

inline constexpr size_t kUuidBytes = 16;

enum class OpenMode : uint8_t { kRead, kCreateExcl, kReadWrite };

class File {
 public:
  virtual ~File() = default;
  File() = default;
  File(const File&) = default;
  File& operator=(const File&) = default;
  File(File&&) = default;
  File& operator=(File&&) = default;
  [[nodiscard]] virtual Result<size_t> write_at(uint64_t off, std::span<const std::byte> data) = 0;
  [[nodiscard]] virtual Result<size_t> read_at(uint64_t off, std::span<std::byte> out) = 0;
  [[nodiscard]] virtual Status sync_data() = 0;
  [[nodiscard]] virtual Status sync_all() = 0;
  [[nodiscard]] virtual Result<uint64_t> size() = 0;
  [[nodiscard]] virtual Status truncate(uint64_t size) = 0;
};

class Fs {
 public:
  virtual ~Fs() = default;
  Fs() = default;
  Fs(const Fs&) = default;
  Fs& operator=(const Fs&) = default;
  Fs(Fs&&) = default;
  Fs& operator=(Fs&&) = default;
  [[nodiscard]] virtual Result<std::unique_ptr<File>> open(const std::string& path,
                                                           OpenMode mode) = 0;
  [[nodiscard]] virtual Status rename(const std::string& from, const std::string& target) = 0;
  [[nodiscard]] virtual Status unlink(const std::string& path) = 0;
  [[nodiscard]] virtual Status sync_dir(const std::string& dir) = 0;
  [[nodiscard]] virtual Status mkdir(const std::string& path) = 0;
  [[nodiscard]] virtual Result<std::vector<std::string>> list(const std::string& dir) = 0;
  [[nodiscard]] virtual Result<bool> exists(const std::string& path) = 0;
  [[nodiscard]] virtual Status lock_exclusive(const std::string& lockfile) = 0;
};

[[nodiscard]] Status write_all(File& file, uint64_t off, std::span<const std::byte> data);
[[nodiscard]] Status atomic_publish(Fs& filesystem, const std::string& dir, const std::string& name,
                                    std::span<const std::byte> data);
[[nodiscard]] std::unique_ptr<Fs> make_posix_fs();
[[nodiscard]] Result<std::array<std::byte, kUuidBytes>> random_uuid();

}  // namespace vesta::fs
