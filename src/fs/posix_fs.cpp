// posix_fs: POSIX implementation of Fs, File, and OS randomness
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "vesta/fs/fs.h"

namespace vesta::fs {
namespace {

constexpr mode_t kFilePermissions = 0644;
constexpr mode_t kDirPermissions = 0755;
constexpr size_t kUuidVersionIndex = 6;
constexpr size_t kUuidVariantIndex = 8;
constexpr std::byte kUuidVersionMask{0x0f};
constexpr std::byte kUuidVersion4{0x40};
constexpr std::byte kUuidVariantMask{0x3f};
constexpr std::byte kUuidVariantRfc{0x80};

struct ErrnoEntry {
  int code;
  const char* name;
};

constexpr std::array<ErrnoEntry, 27> kErrnoTable{{
    {.code = EACCES, .name = "EACCES"},
    {.code = EAGAIN, .name = "EAGAIN"},
    {.code = EBADF, .name = "EBADF"},
    {.code = EBUSY, .name = "EBUSY"},
    {.code = EDQUOT, .name = "EDQUOT"},
    {.code = EEXIST, .name = "EEXIST"},
    {.code = EFAULT, .name = "EFAULT"},
    {.code = EFBIG, .name = "EFBIG"},
    {.code = EINTR, .name = "EINTR"},
    {.code = EINVAL, .name = "EINVAL"},
    {.code = EIO, .name = "EIO"},
    {.code = EISDIR, .name = "EISDIR"},
    {.code = ELOOP, .name = "ELOOP"},
    {.code = EMFILE, .name = "EMFILE"},
    {.code = ENAMETOOLONG, .name = "ENAMETOOLONG"},
    {.code = ENFILE, .name = "ENFILE"},
    {.code = ENODEV, .name = "ENODEV"},
    {.code = ENOENT, .name = "ENOENT"},
    {.code = ENOMEM, .name = "ENOMEM"},
    {.code = ENOSPC, .name = "ENOSPC"},
    {.code = ENOTDIR, .name = "ENOTDIR"},
    {.code = ENOTEMPTY, .name = "ENOTEMPTY"},
    {.code = EOPNOTSUPP, .name = "EOPNOTSUPP"},
    {.code = EOVERFLOW, .name = "EOVERFLOW"},
    {.code = EPERM, .name = "EPERM"},
    {.code = EROFS, .name = "EROFS"},
    {.code = EXDEV, .name = "EXDEV"},
}};

std::string errno_name(int err) {
  for (const auto& entry : kErrnoTable) {
    if (entry.code == err) {
      return entry.name;
    }
  }
  return "ERRNO_" + std::to_string(err);
}

Status io_status(int err) { return make_status(Code::kIoError, errno_name(err)); }

std::unexpected<Status> io_error(int err) { return make_error(Code::kIoError, errno_name(err)); }

int open_retry_eintr(const char* path, int flags, mode_t mode) {
  while (true) {
    const int descriptor = std::invoke(::open, path, flags, mode);
    if (descriptor >= 0 || errno != EINTR) {
      return descriptor;
    }
  }
}

bool fits_off_t(uint64_t value) {
  return value <= static_cast<uint64_t>(std::numeric_limits<off_t>::max());
}

class PosixFile final : public File {
 public:
  explicit PosixFile(int descriptor) : fd_(descriptor) {}
  ~PosixFile() override {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  PosixFile(const PosixFile&) = delete;
  PosixFile& operator=(const PosixFile&) = delete;
  PosixFile(PosixFile&&) = delete;
  PosixFile& operator=(PosixFile&&) = delete;

  Result<size_t> write_at(uint64_t off, std::span<const std::byte> data) override {
    if (data.empty()) {
      return size_t{0};
    }
    if (!fits_off_t(off)) {
      return io_error(EINVAL);
    }
    while (true) {
      const ssize_t transferred = ::pwrite(fd_, data.data(), data.size(), static_cast<off_t>(off));
      if (transferred >= 0) {
        return static_cast<size_t>(transferred);
      }
      if (errno != EINTR) {
        return io_error(errno);
      }
    }
  }

  Result<size_t> read_at(uint64_t off, std::span<std::byte> out) override {
    if (out.empty()) {
      return size_t{0};
    }
    if (!fits_off_t(off)) {
      return io_error(EINVAL);
    }
    while (true) {
      const ssize_t transferred = ::pread(fd_, out.data(), out.size(), static_cast<off_t>(off));
      if (transferred >= 0) {
        return static_cast<size_t>(transferred);
      }
      if (errno != EINTR) {
        return io_error(errno);
      }
    }
  }

  Status sync_data() override {
    if (::fdatasync(fd_) == 0) {
      return make_status(Code::kOk);
    }
    return io_status(errno);
  }

  Status sync_all() override {
    if (::fsync(fd_) == 0) {
      return make_status(Code::kOk);
    }
    return io_status(errno);
  }

  Result<uint64_t> size() override {
    struct stat info{};
    if (::fstat(fd_, &info) != 0) {
      return io_error(errno);
    }
    if (info.st_size < 0) {
      return io_error(EINVAL);
    }
    return static_cast<uint64_t>(info.st_size);
  }

  Status truncate(uint64_t new_size) override {
    if (!fits_off_t(new_size)) {
      return io_status(EINVAL);
    }
    while (true) {
      if (::ftruncate(fd_, static_cast<off_t>(new_size)) == 0) {
        return make_status(Code::kOk);
      }
      if (errno != EINTR) {
        return io_status(errno);
      }
    }
  }

 private:
  int fd_ = -1;
};

class PosixFs final : public Fs {
 public:
  PosixFs() = default;
  PosixFs(const PosixFs&) = delete;
  PosixFs& operator=(const PosixFs&) = delete;
  PosixFs(PosixFs&&) = delete;
  PosixFs& operator=(PosixFs&&) = delete;
  ~PosixFs() override {
    std::lock_guard<std::mutex> lock(mu_);
    for (int descriptor : lock_fds_) {
      ::close(descriptor);
    }
  }

  Result<std::unique_ptr<File>> open(const std::string& path, OpenMode mode) override {
    int flags = O_CLOEXEC;
    mode_t perm = 0;
    switch (mode) {
      case OpenMode::kRead:
        flags |= O_RDONLY;
        break;
      case OpenMode::kCreateExcl:
        flags |= O_RDWR | O_CREAT | O_EXCL;
        perm = kFilePermissions;
        break;
      case OpenMode::kReadWrite:
        flags |= O_RDWR;
        break;
    }
    const int descriptor = open_retry_eintr(path.c_str(), flags, perm);
    if (descriptor < 0) {
      return io_error(errno);
    }
    return std::make_unique<PosixFile>(descriptor);
  }

  Status rename(const std::string& from, const std::string& target) override {
    if (::rename(from.c_str(), target.c_str()) == 0) {
      return make_status(Code::kOk);
    }
    return io_status(errno);
  }

  Status unlink(const std::string& path) override {
    if (::unlink(path.c_str()) == 0) {
      return make_status(Code::kOk);
    }
    return io_status(errno);
  }

  Status sync_dir(const std::string& dir) override {
    const int descriptor = open_retry_eintr(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    if (descriptor < 0) {
      return io_status(errno);
    }
    const int result = ::fsync(descriptor);
    const int saved = errno;
    ::close(descriptor);
    if (result != 0) {
      return io_status(saved);
    }
    return make_status(Code::kOk);
  }

  Status mkdir(const std::string& path) override {
    if (::mkdir(path.c_str(), kDirPermissions) == 0) {
      return make_status(Code::kOk);
    }
    return io_status(errno);
  }

  Result<std::vector<std::string>> list(const std::string& dir) override {
    std::error_code error;
    std::filesystem::directory_iterator entry(dir, error);
    if (error) {
      return io_error(error.value());
    }
    std::vector<std::string> names;
    const std::filesystem::directory_iterator end;
    while (entry != end) {
      names.push_back(entry->path().filename().string());
      entry.increment(error);
      if (error) {
        return io_error(error.value());
      }
    }
    std::ranges::sort(names);
    return names;
  }

  Result<bool> exists(const std::string& path) override {
    struct stat info{};
    if (::stat(path.c_str(), &info) == 0) {
      return true;
    }
    if (errno == ENOENT || errno == ENOTDIR) {
      return false;
    }
    return io_error(errno);
  }

  Status lock_exclusive(const std::string& lockfile) override {
    const int descriptor =
        open_retry_eintr(lockfile.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, kFilePermissions);
    if (descriptor < 0) {
      return io_status(errno);
    }
    while (::flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
      if (errno == EINTR) {
        continue;
      }
      const int saved = errno;
      ::close(descriptor);
      return io_status(saved);
    }
    std::lock_guard<std::mutex> lock(mu_);
    lock_fds_.push_back(descriptor);
    return make_status(Code::kOk);
  }

 private:
  std::mutex mu_;
  std::vector<int> lock_fds_;
};

}

std::unique_ptr<Fs> make_posix_fs() { return std::make_unique<PosixFs>(); }

Result<std::array<std::byte, kUuidBytes>> random_uuid() {
  const int descriptor = open_retry_eintr("/dev/urandom", O_RDONLY | O_CLOEXEC, 0);
  if (descriptor < 0) {
    return io_error(errno);
  }
  std::array<std::byte, kUuidBytes> out{};
  size_t done = 0;
  while (done < out.size()) {
    const ssize_t transferred = ::read(descriptor, out.data() + done, out.size() - done);
    if (transferred > 0) {
      done += static_cast<size_t>(transferred);
      continue;
    }
    if (transferred == 0) {
      ::close(descriptor);
      return make_error(Code::kIoError, "EIO");
    }
    if (errno != EINTR) {
      const int saved = errno;
      ::close(descriptor);
      return io_error(saved);
    }
  }
  ::close(descriptor);
  std::get<kUuidVersionIndex>(out) =
      (std::get<kUuidVersionIndex>(out) & kUuidVersionMask) | kUuidVersion4;
  std::get<kUuidVariantIndex>(out) =
      (std::get<kUuidVariantIndex>(out) & kUuidVariantMask) | kUuidVariantRfc;
  return out;
}

}
