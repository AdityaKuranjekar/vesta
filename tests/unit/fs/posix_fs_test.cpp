// posix_fs_test: unit tests for PosixFs, write_all, and atomic_publish
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vesta/fs/fs.h"

namespace vesta::fs {
namespace {

std::vector<std::byte> to_bytes(std::string_view s) {
  std::vector<std::byte> out(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    out[i] = static_cast<std::byte>(static_cast<unsigned char>(s[i]));
  }
  return out;
}

std::string from_bytes(std::span<const std::byte> data) {
  std::string out(data.size(), '\0');
  for (size_t i = 0; i < data.size(); ++i) {
    out[i] = static_cast<char>(std::to_integer<unsigned char>(data[i]));
  }
  return out;
}

class TempDir {
 public:
  TempDir() {
    static std::atomic<uint64_t> counter{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const uint64_t id = counter.fetch_add(1);
    path_ = std::filesystem::temp_directory_path() /
            ("vesta_posix_fs_test_" + std::to_string(stamp) + "_" + std::to_string(id));
    std::filesystem::create_directories(path_);
  }

  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  std::string path() const { return path_.string(); }
  std::string child(std::string_view name) const { return (path_ / name).string(); }

 private:
  std::filesystem::path path_;
};

class ShortWriteFile final : public File {
 public:
  ShortWriteFile(size_t max_chunk, int fail_after_calls, bool return_zero)
      : max_chunk_(max_chunk), fail_after_calls_(fail_after_calls), return_zero_(return_zero) {}

  Result<size_t> write_at(uint64_t off, std::span<const std::byte> data) override {
    ++calls_;
    if (fail_after_calls_ >= 0 && calls_ > fail_after_calls_) {
      return make_error(Code::kIoError, "EIO");
    }
    if (return_zero_) {
      return size_t{0};
    }
    const size_t n = std::min(max_chunk_, data.size());
    const size_t end = static_cast<size_t>(off) + n;
    if (end > buf_.size()) {
      buf_.resize(end, std::byte{0});
    }
    std::copy_n(data.begin(), n, buf_.begin() + static_cast<std::ptrdiff_t>(off));
    return n;
  }

  Result<size_t> read_at(uint64_t, std::span<std::byte>) override { return size_t{0}; }
  Status sync_data() override { return make_status(Code::kOk); }
  Status sync_all() override { return make_status(Code::kOk); }
  Result<uint64_t> size() override { return static_cast<uint64_t>(buf_.size()); }
  Status truncate(uint64_t) override { return make_status(Code::kOk); }

  int calls() const { return calls_; }
  const std::vector<std::byte>& buf() const { return buf_; }

 private:
  size_t max_chunk_;
  int fail_after_calls_;
  bool return_zero_;
  int calls_ = 0;
  std::vector<std::byte> buf_;
};

class RecordingFs final : public Fs {
 public:
  RecordingFs(bool stale_tmp, bool fail_sync) : stale_tmp_(stale_tmp), fail_sync_(fail_sync) {}

  class RecordingFile final : public File {
   public:
    RecordingFile(std::vector<std::string>& ops, bool fail_sync)
        : ops_(ops), fail_sync_(fail_sync) {}

    Result<size_t> write_at(uint64_t off, std::span<const std::byte> data) override {
      ops_.push_back("write " + std::to_string(off) + " " + std::to_string(data.size()));
      return data.size();
    }
    Result<size_t> read_at(uint64_t, std::span<std::byte>) override { return size_t{0}; }
    Status sync_data() override {
      ops_.push_back("sync_data");
      return make_status(Code::kOk);
    }
    Status sync_all() override {
      ops_.push_back("sync_all");
      if (fail_sync_) {
        return make_status(Code::kIoError, "EIO");
      }
      return make_status(Code::kOk);
    }
    Result<uint64_t> size() override { return uint64_t{0}; }
    Status truncate(uint64_t) override { return make_status(Code::kOk); }

   private:
    std::vector<std::string>& ops_;
    bool fail_sync_;
  };

  Result<std::unique_ptr<File>> open(const std::string& path, OpenMode mode) override {
    const std::string mode_str = mode == OpenMode::kCreateExcl ? "create_excl" : "other";
    ops_.push_back("open " + path + " " + mode_str);
    return std::make_unique<RecordingFile>(ops_, fail_sync_);
  }
  Status rename(const std::string& from, const std::string& to) override {
    ops_.push_back("rename " + from + " " + to);
    return make_status(Code::kOk);
  }
  Status unlink(const std::string& path) override {
    ops_.push_back("unlink " + path);
    stale_tmp_ = false;
    return make_status(Code::kOk);
  }
  Status sync_dir(const std::string& dir) override {
    ops_.push_back("sync_dir " + dir);
    return make_status(Code::kOk);
  }
  Status mkdir(const std::string&) override { return make_status(Code::kOk); }
  Result<std::vector<std::string>> list(const std::string&) override {
    return std::vector<std::string>{};
  }
  Result<bool> exists(const std::string&) override { return stale_tmp_; }
  Status lock_exclusive(const std::string&) override { return make_status(Code::kOk); }

  const std::vector<std::string>& ops() const { return ops_; }

 private:
  bool stale_tmp_;
  bool fail_sync_;
  std::vector<std::string> ops_;
};

TEST(UT_POSIXFS, WriteReadRoundTrip) {
  TempDir tmp;
  auto fs = make_posix_fs();
  const std::string sub = tmp.child("sub");
  ASSERT_TRUE(fs->mkdir(sub).ok());
  auto sub_exists = fs->exists(sub);
  ASSERT_TRUE(sub_exists.has_value());
  EXPECT_TRUE(*sub_exists);

  const std::string file_path = sub + "/a.wal";
  auto created = fs->open(file_path, OpenMode::kCreateExcl);
  ASSERT_TRUE(created.has_value());

  const auto payload = to_bytes("hello vesta posix fs");
  ASSERT_TRUE(write_all(**created, 0, payload).ok());
  EXPECT_TRUE((*created)->sync_data().ok());
  EXPECT_TRUE((*created)->sync_all().ok());
  created->reset();

  auto entries1 = fs->list(sub);
  ASSERT_TRUE(entries1.has_value());
  EXPECT_EQ(*entries1, (std::vector<std::string>{"a.wal"}));

  const std::string renamed_path = sub + "/b.wal";
  ASSERT_TRUE(fs->rename(file_path, renamed_path).ok());
  ASSERT_TRUE(fs->sync_dir(sub).ok());

  auto ro = fs->open(renamed_path, OpenMode::kRead);
  ASSERT_TRUE(ro.has_value());
  std::vector<std::byte> read_buf(payload.size());
  auto nread = (*ro)->read_at(0, read_buf);
  ASSERT_TRUE(nread.has_value());
  EXPECT_EQ(*nread, payload.size());
  EXPECT_EQ(from_bytes(read_buf), "hello vesta posix fs");

  auto ro_write = (*ro)->write_at(0, payload);
  ASSERT_FALSE(ro_write.has_value());
  EXPECT_EQ(ro_write.error().code, Code::kIoError);
  EXPECT_EQ(ro_write.error().msg, "EBADF");
  ro->reset();

  auto rw = fs->open(renamed_path, OpenMode::kReadWrite);
  ASSERT_TRUE(rw.has_value());
  ASSERT_TRUE(write_all(**rw, 5, to_bytes("!")).ok());
  std::vector<std::byte> check_buf(6);
  auto n2 = (*rw)->read_at(0, check_buf);
  ASSERT_TRUE(n2.has_value());
  EXPECT_EQ(from_bytes(check_buf), "hello!");
  rw->reset();

  ASSERT_TRUE(fs->unlink(renamed_path).ok());
  auto after_unlink = fs->exists(renamed_path);
  ASSERT_TRUE(after_unlink.has_value());
  EXPECT_FALSE(*after_unlink);

  const std::string secret = tmp.child("secret_tenant_998877_missing");
  auto r_missing = fs->open(secret, OpenMode::kRead);
  ASSERT_FALSE(r_missing.has_value());
  EXPECT_EQ(r_missing.error().code, Code::kIoError);
  EXPECT_EQ(r_missing.error().msg, "ENOENT");
  EXPECT_EQ(r_missing.error().msg.find("secret_tenant"), std::string::npos);

  ShortWriteFile ok_file(3, -1, false);
  const auto alpha = to_bytes("abcdefghijklmnopqrstuvwxyz");
  ASSERT_TRUE(write_all(ok_file, 4, alpha).ok());
  EXPECT_EQ(ok_file.calls(), 9);
  EXPECT_EQ(from_bytes(std::span<const std::byte>(ok_file.buf()).subspan(4)),
            "abcdefghijklmnopqrstuvwxyz");

  ShortWriteFile failing_file(3, 2, false);
  Status s_err = write_all(failing_file, 0, alpha);
  EXPECT_EQ(s_err.code, Code::kIoError);
  EXPECT_EQ(s_err.msg, "EIO");
  EXPECT_EQ(failing_file.calls(), 3);

  ShortWriteFile zero_file(3, -1, true);
  EXPECT_EQ(write_all(zero_file, 0, alpha).code, Code::kIoError);

  auto u1 = random_uuid();
  auto u2 = random_uuid();
  ASSERT_TRUE(u1.has_value());
  ASSERT_TRUE(u2.has_value());
  EXPECT_NE(*u1, *u2);
  EXPECT_NE(*u1, (std::array<std::byte, 16>{}));
}

TEST(UT_POSIXFS, CreateExclFailsIfExists) {
  TempDir tmp;
  auto fs = make_posix_fs();
  const std::string file_path = tmp.child("secret_excl.bin");

  auto first = fs->open(file_path, OpenMode::kCreateExcl);
  ASSERT_TRUE(first.has_value());
  first->reset();

  auto second = fs->open(file_path, OpenMode::kCreateExcl);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code, Code::kIoError);
  EXPECT_EQ(second.error().msg, "EEXIST");
  EXPECT_EQ(second.error().msg.find("secret_excl"), std::string::npos);

  auto missing_rw = fs->open(tmp.child("does_not_exist"), OpenMode::kReadWrite);
  ASSERT_FALSE(missing_rw.has_value());
  EXPECT_EQ(missing_rw.error().code, Code::kIoError);
  EXPECT_EQ(missing_rw.error().msg, "ENOENT");
}

TEST(UT_POSIXFS, TruncateAndSize) {
  TempDir tmp;
  auto fs = make_posix_fs();
  const std::string file_path = tmp.child("sizing.bin");

  auto f = fs->open(file_path, OpenMode::kCreateExcl);
  ASSERT_TRUE(f.has_value());

  auto sz0 = (*f)->size();
  ASSERT_TRUE(sz0.has_value());
  EXPECT_EQ(*sz0, 0U);

  const auto payload = to_bytes("0123456789");
  ASSERT_TRUE(write_all(**f, 0, payload).ok());
  auto sz1 = (*f)->size();
  ASSERT_TRUE(sz1.has_value());
  EXPECT_EQ(*sz1, 10U);

  ASSERT_TRUE((*f)->truncate(4).ok());
  auto sz2 = (*f)->size();
  ASSERT_TRUE(sz2.has_value());
  EXPECT_EQ(*sz2, 4U);

  std::vector<std::byte> buf(4);
  auto n = (*f)->read_at(0, buf);
  ASSERT_TRUE(n.has_value());
  EXPECT_EQ(*n, 4U);
  EXPECT_EQ(from_bytes(buf), "0123");

  ASSERT_TRUE((*f)->truncate(8).ok());
  auto sz3 = (*f)->size();
  ASSERT_TRUE(sz3.has_value());
  EXPECT_EQ(*sz3, 8U);
}

TEST(UT_POSIXFS, AtomicPublishReplaces) {
  TempDir tmp;
  auto fs = make_posix_fs();

  const auto v1 = to_bytes("version-1");
  ASSERT_TRUE(atomic_publish(*fs, tmp.path(), "MANIFEST", v1).ok());

  auto has_tmp = fs->exists(tmp.child("MANIFEST.tmp"));
  ASSERT_TRUE(has_tmp.has_value());
  EXPECT_FALSE(*has_tmp);

  auto f1 = fs->open(tmp.child("MANIFEST"), OpenMode::kRead);
  ASSERT_TRUE(f1.has_value());
  std::vector<std::byte> buf1(v1.size());
  auto n1 = (*f1)->read_at(0, buf1);
  ASSERT_TRUE(n1.has_value());
  EXPECT_EQ(from_bytes(buf1), "version-1");
  f1->reset();

  auto stale = fs->open(tmp.child("MANIFEST.tmp"), OpenMode::kCreateExcl);
  ASSERT_TRUE(stale.has_value());
  ASSERT_TRUE(write_all(**stale, 0, to_bytes("stale")).ok());
  stale->reset();

  const auto v2 = to_bytes("version-2-updated");
  ASSERT_TRUE(atomic_publish(*fs, tmp.path(), "MANIFEST", v2).ok());

  auto f2 = fs->open(tmp.child("MANIFEST"), OpenMode::kRead);
  ASSERT_TRUE(f2.has_value());
  std::vector<std::byte> buf2(v2.size());
  auto n2 = (*f2)->read_at(0, buf2);
  ASSERT_TRUE(n2.has_value());
  EXPECT_EQ(from_bytes(buf2), "version-2-updated");

  const auto data = to_bytes("abc");
  RecordingFs fresh(false, false);
  ASSERT_TRUE(atomic_publish(fresh, "/d", "m", data).ok());
  const std::vector<std::string> expected_fresh{
      "open /d/m.tmp create_excl", "write 0 3", "sync_all", "rename /d/m.tmp /d/m", "sync_dir /d",
  };
  EXPECT_EQ(fresh.ops(), expected_fresh);

  RecordingFs stale_rec(true, false);
  ASSERT_TRUE(atomic_publish(stale_rec, "/d", "m", data).ok());
  const std::vector<std::string> expected_stale{
      "unlink /d/m.tmp", "open /d/m.tmp create_excl", "write 0 3",
      "sync_all",        "rename /d/m.tmp /d/m",      "sync_dir /d",
  };
  EXPECT_EQ(stale_rec.ops(), expected_stale);

  RecordingFs sync_fail(false, true);
  Status s = atomic_publish(sync_fail, "/d", "m", data);
  EXPECT_EQ(s.code, Code::kIoError);
  EXPECT_EQ(s.msg, "EIO");
  const std::vector<std::string> expected_fail{
      "open /d/m.tmp create_excl",
      "write 0 3",
      "sync_all",
  };
  EXPECT_EQ(sync_fail.ops(), expected_fail);
}

TEST(UT_POSIXFS, LockExclusiveConflicts) {
  TempDir tmp;
  const std::string lockfile = tmp.child("LOCK");

  auto fs1 = make_posix_fs();
  auto fs2 = make_posix_fs();

  ASSERT_TRUE(fs1->lock_exclusive(lockfile).ok());

  Status contended = fs2->lock_exclusive(lockfile);
  EXPECT_EQ(contended.code, Code::kIoError);
  EXPECT_EQ(contended.msg, "EAGAIN");

  fs1.reset();
  ASSERT_TRUE(fs2->lock_exclusive(lockfile).ok());
}

}  // namespace
}  // namespace vesta::fs
