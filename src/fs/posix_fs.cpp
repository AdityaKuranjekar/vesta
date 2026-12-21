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

struct ErrnoEntry {
  int code;
  const char* name;
};

constexpr std::array<ErrnoEntry, 27> kErrnoTable{{
    {EACCES, "EACCES"},
    {EAGAIN, "EAGAIN"},
    {EBADF, "EBADF"},
    {EBUSY, "EBUSY"},
    {EDQUOT, "EDQUOT"},
    {EEXIST, "EEXIST"},
    {EFAULT, "EFAULT"},
    {EFBIG, "EFBIG"},
    {EINTR, "EINTR"},
    {EINVAL, "EINVAL"},
    {EIO, "EIO"},
    {EISDIR, "EISDIR"},
    {ELOOP, "ELOOP"},
    {EMFILE, "EMFILE"},
    {ENAMETOOLONG, "ENAMETOOLONG"},
    {ENFILE, "ENFILE"},
    {ENODEV, "ENODEV"},
    {ENOENT, "ENOENT"},
    {ENOMEM, "ENOMEM"},
    {ENOSPC, "ENOSPC"},
    {ENOTDIR, "ENOTDIR"},
    {ENOTEMPTY, "ENOTEMPTY"},
    {EOPNOTSUPP, "EOPNOTSUPP"},
    {EOVERFLOW, "EOVERFLOW"},
    {EPERM, "EPERM"},
    {EROFS, "EROFS"},
    {EXDEV, "EXDEV"},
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
    const int fd = ::open(path, flags, mode);
    if (fd >= 0 || errno != EINTR) {
      return fd;
    }
  }
}

bool fits_off_t(uint64_t value) {
  return value <= static_cast<uint64_t>(std::numeric_limits<off_t>::max());
}

class PosixFile final : public File {
 public:
  explicit PosixFile(int fd) : fd_(fd) {}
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
      const ssize_t n = ::pwrite(fd_, data.data(), data.size(), static_cast<off_t>(off));
      if (n >= 0) {
        return static_cast<size_t>(n);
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
      const ssize_t n = ::pread(fd_, out.data(), out.size(), static_cast<off_t>(off));
      if (n >= 0) {
        return static_cast<size_t>(n);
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
    struct stat st{};
    if (::fstat(fd_, &st) != 0) {
      return io_error(errno);
    }
    if (st.st_size < 0) {
      return io_error(EINVAL);
    }
    return static_cast<uint64_t>(st.st_size);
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
    for (int fd : lock_fds_) {
      ::close(fd);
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
        perm = 0644;
        break;
      case OpenMode::kReadWrite:
        flags |= O_RDWR;
        break;
    }
    const int fd = open_retry_eintr(path.c_str(), flags, perm);
    if (fd < 0) {
      return io_error(errno);
    }
    return std::make_unique<PosixFile>(fd);
  }

  Status rename(const std::string& from, const std::string& to) override {
    if (::rename(from.c_str(), to.c_str()) == 0) {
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
    const int fd = open_retry_eintr(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    if (fd < 0) {
      return io_status(errno);
    }
    const int rc = ::fsync(fd);
    const int saved = errno;
    ::close(fd);
    if (rc != 0) {
      return io_status(saved);
    }
    return make_status(Code::kOk);
  }

  Status mkdir(const std::string& path) override {
    if (::mkdir(path.c_str(), 0755) == 0) {
      return make_status(Code::kOk);
    }
    return io_status(errno);
  }

  Result<std::vector<std::string>> list(const std::string& dir) override {
    std::error_code ec;
    std::filesystem::directory_iterator it(dir, ec);
    if (ec) {
      return io_error(ec.value());
    }
    std::vector<std::string> names;
    const std::filesystem::directory_iterator end;
    while (it != end) {
      names.push_back(it->path().filename().string());
      it.increment(ec);
      if (ec) {
        return io_error(ec.value());
      }
    }
    std::ranges::sort(names);
    return names;
  }

  Result<bool> exists(const std::string& path) override {
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0) {
      return true;
    }
    if (errno == ENOENT || errno == ENOTDIR) {
      return false;
    }
    return io_error(errno);
  }

  Status lock_exclusive(const std::string& lockfile) override {
    const int fd = open_retry_eintr(lockfile.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
      return io_status(errno);
    }
    while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
      if (errno == EINTR) {
        continue;
      }
      const int saved = errno;
      ::close(fd);
      return io_status(saved);
    }
    std::lock_guard<std::mutex> lock(mu_);
    lock_fds_.push_back(fd);
    return make_status(Code::kOk);
  }

 private:
  std::mutex mu_;
  std::vector<int> lock_fds_;
};

}

std::unique_ptr<Fs> make_posix_fs() { return std::make_unique<PosixFs>(); }

Result<std::array<std::byte, 16>> random_uuid() {
  const int fd = open_retry_eintr("/dev/urandom", O_RDONLY | O_CLOEXEC, 0);
  if (fd < 0) {
    return io_error(errno);
  }
  std::array<std::byte, 16> out{};
  size_t done = 0;
  while (done < out.size()) {
    const ssize_t n = ::read(fd, out.data() + done, out.size() - done);
    if (n > 0) {
      done += static_cast<size_t>(n);
      continue;
    }
    if (n == 0) {
      ::close(fd);
      return make_error(Code::kIoError, "EIO");
    }
    if (errno != EINTR) {
      const int saved = errno;
      ::close(fd);
      return io_error(saved);
    }
  }
  ::close(fd);
  out[6] = (out[6] & std::byte{0x0f}) | std::byte{0x40};
  out[8] = (out[8] & std::byte{0x3f}) | std::byte{0x80};
  return out;
}

}
