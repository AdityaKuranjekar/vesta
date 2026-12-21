// crash_fs_test: unit tests for CrashFs durability, crash modes, trace, and faults
#include "vesta/fs/crash_fs.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace vesta::fs {
namespace {

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> out(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    out[i] = static_cast<std::byte>(static_cast<unsigned char>(text[i]));
  }
  return out;
}

std::vector<std::byte> read_whole_file(Fs& fs, const std::string& path) {
  auto file = fs.open(path, OpenMode::kRead);
  EXPECT_TRUE(file.has_value());
  if (!file.has_value()) {
    return {};
  }
  auto sz = (*file)->size();
  EXPECT_TRUE(sz.has_value());
  if (!sz.has_value()) {
    return {};
  }
  std::vector<std::byte> buf(static_cast<size_t>(*sz));
  if (!buf.empty()) {
    auto n = (*file)->read_at(0, buf);
    EXPECT_TRUE(n.has_value());
    EXPECT_EQ(*n, buf.size());
  }
  return buf;
}

void verify_zero_tail_and_random_pages() {
  const auto base = to_bytes("durable-prefix");
  const std::vector<std::byte> appended(64, std::byte{0xAB});
  for (uint64_t seed = 1; seed <= 16; ++seed) {
    CrashFs fs(seed);
    auto f = fs.open("z.wal", OpenMode::kCreateExcl);
    ASSERT_TRUE(f.has_value());
    ASSERT_TRUE((*f)->write_at(0, base).has_value());
    ASSERT_TRUE((*f)->sync_all().ok());
    ASSERT_TRUE(fs.sync_dir(".").ok());
    ASSERT_TRUE((*f)->write_at(base.size(), appended).has_value());
    fs.crash(CrashMode::kZeroTail);
    const auto after = read_whole_file(fs, "z.wal");
    ASSERT_EQ(after.size(), base.size() + appended.size());
    EXPECT_TRUE(std::equal(base.begin(), base.end(), after.begin()));
    EXPECT_EQ(after.back(), std::byte{0x00});
  }

  constexpr size_t kNumPages = 8;
  constexpr size_t kPage = 4096;
  std::vector<std::byte> payload(kNumPages * kPage);
  for (size_t p = 0; p < kNumPages; ++p) {
    std::fill_n(payload.begin() + static_cast<std::ptrdiff_t>(p * kPage), kPage,
                static_cast<std::byte>(0x10 + p));
  }
  bool saw_non_prefix = false;
  for (uint64_t seed = 1; seed <= 64; ++seed) {
    CrashFs fs(seed);
    auto f = fs.open("p.wal", OpenMode::kCreateExcl);
    ASSERT_TRUE(f.has_value());
    ASSERT_TRUE(fs.sync_dir(".").ok());
    ASSERT_TRUE((*f)->write_at(0, payload).has_value());
    fs.crash(CrashMode::kRandomSubsetPages);
    const auto after = read_whole_file(fs, "p.wal");
    EXPECT_NE(after, payload);
    bool saw_zero_page = false;
    for (size_t p = 0; p < kNumPages; ++p) {
      const size_t off = p * kPage;
      const bool present =
          (off + kPage <= after.size()) && (after[off] == static_cast<std::byte>(0x10 + p));
      if (!present) {
        saw_zero_page = true;
      } else if (saw_zero_page) {
        saw_non_prefix = true;
      }
    }
  }
  EXPECT_TRUE(saw_non_prefix);
}

void verify_crash_point_and_faults() {
  CrashFs fs(5);
  ASSERT_TRUE(fs.mkdir("d").ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());
  fs.arm_crash_at(3);
  auto f = fs.open("d/a", OpenMode::kCreateExcl);
  ASSERT_TRUE(f.has_value());
  EXPECT_EQ(fs.op_count(), 3U);
  EXPECT_THROW((void)(*f)->write_at(0, to_bytes("never")), CrashPoint);
  EXPECT_EQ(fs.op_count(), 3U);
  EXPECT_EQ(*(*f)->size(), 0U);
  fs.crash();
  EXPECT_FALSE(*fs.exists("d/a"));

  fs.arm_crash_at(fs.op_count());
  fs.disarm_crash();
  auto f2 = fs.open("d/f", OpenMode::kCreateExcl);
  ASSERT_TRUE(f2.has_value());
  ASSERT_TRUE(fs.sync_dir("d").ok());

  const auto data = to_bytes("0123456789");
  fs.inject(FaultKind::kShortWrite, fs.op_count());
  auto w1 = (*f2)->write_at(0, data);
  ASSERT_TRUE(w1.has_value());
  EXPECT_GT(*w1, 0U);
  EXPECT_LT(*w1, data.size());
  auto w2 = (*f2)->write_at(*w1, std::span<const std::byte>(data).subspan(*w1));
  ASSERT_TRUE(w2.has_value());
  EXPECT_EQ(*w1 + *w2, data.size());

  fs.inject(FaultKind::kWriteEio, fs.op_count());
  EXPECT_EQ((*f2)->write_at(data.size(), to_bytes("x")).error().code, Code::kIoError);
  fs.inject(FaultKind::kEnospc, fs.op_count());
  EXPECT_EQ((*f2)->write_at(data.size(), to_bytes("x")).error().code, Code::kIoError);
  fs.inject(FaultKind::kSyncEio, fs.op_count());
  EXPECT_EQ((*f2)->sync_data().code, Code::kIoError);
  EXPECT_TRUE(fs.durable_bytes("d/f")->empty());

  ASSERT_TRUE(fs.rename("d/f", "d/g").ok());
  fs.inject(FaultKind::kDirSyncEio, fs.op_count());
  EXPECT_EQ(fs.sync_dir("d").code, Code::kIoError);
  fs.crash();
  EXPECT_TRUE(*fs.exists("d/f"));
  EXPECT_FALSE(*fs.exists("d/g"));
}

void verify_stall_sync_gate_and_locks() {
  CrashFs fs(17);
  auto f = fs.open("wal.seg", OpenMode::kCreateExcl);
  ASSERT_TRUE(f.has_value());
  ASSERT_TRUE(fs.sync_dir(".").ok());
  const auto data = to_bytes("batch-record-payload");
  ASSERT_TRUE((*f)->write_at(0, data).has_value());

  std::mutex gate_mu;
  std::condition_variable gate_cv;
  bool entered = false;
  bool release = false;

  fs.inject(FaultKind::kStallSync, fs.op_count());
  fs.set_sync_gate([&]() {
    std::unique_lock<std::mutex> lock(gate_mu);
    entered = true;
    gate_cv.notify_all();
    gate_cv.wait(lock, [&]() { return release; });
  });

  Status sync_status;
  std::thread writer([&]() { sync_status = (*f)->sync_data(); });
  {
    std::unique_lock<std::mutex> lock(gate_mu);
    gate_cv.wait(lock, [&]() { return entered; });
  }
  EXPECT_TRUE(fs.durable_bytes("wal.seg")->empty());
  EXPECT_TRUE(*fs.exists("wal.seg"));
  {
    std::lock_guard<std::mutex> lock(gate_mu);
    release = true;
    gate_cv.notify_all();
  }
  writer.join();
  EXPECT_TRUE(sync_status.ok());
  EXPECT_EQ(*fs.durable_bytes("wal.seg"), data);

  fs.set_sync_gate({});
  std::atomic<int> uninjected_calls{0};
  fs.set_sync_gate([&]() { uninjected_calls.fetch_add(1); });
  ASSERT_TRUE((*f)->sync_all().ok());
  EXPECT_EQ(uninjected_calls.load(), 1);
  fs.set_sync_gate({});

  ASSERT_TRUE(fs.mkdir("store").ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());
  ASSERT_TRUE(fs.lock_exclusive("store/LOCK").ok());
  EXPECT_EQ(fs.lock_exclusive("store/LOCK").code, Code::kIoError);
  fs.crash();
  EXPECT_TRUE(fs.lock_exclusive("store/LOCK").ok());
}

void verify_trace_and_dir_semantics() {
  CrashFs fs(29);
  const auto data = to_bytes("blob-payload");
  ASSERT_TRUE(fs.mkdir("blobs").ok());
  auto f = fs.open("blobs/b1", OpenMode::kCreateExcl);
  ASSERT_TRUE(f.has_value());
  ASSERT_TRUE((*f)->write_at(0, data).has_value());
  ASSERT_TRUE((*f)->sync_all().ok());
  ASSERT_TRUE(fs.sync_dir("blobs").ok());
  fs.crash();
  EXPECT_FALSE(*fs.exists("blobs"));
  EXPECT_FALSE(*fs.exists("blobs/b1"));

  CrashFs tfs(3);
  ASSERT_TRUE(tfs.mkdir("d").ok());
  ASSERT_TRUE(tfs.sync_dir(".").ok());
  auto tf = tfs.open("d/1.wal.tmp", OpenMode::kCreateExcl);
  ASSERT_TRUE(tf.has_value());
  ASSERT_TRUE((*tf)->write_at(0, std::vector<std::byte>(48, std::byte{0x11})).has_value());
  ASSERT_TRUE((*tf)->sync_all().ok());
  ASSERT_TRUE(tfs.rename("d/1.wal.tmp", "d/1.wal").ok());
  ASSERT_TRUE(tfs.sync_dir("d").ok());
  auto rw = tfs.open("d/1.wal", OpenMode::kReadWrite);
  ASSERT_TRUE(rw.has_value());
  ASSERT_TRUE((*rw)->write_at(48, std::vector<std::byte>(16, std::byte{0x22})).has_value());
  ASSERT_TRUE((*rw)->sync_data().ok());
  ASSERT_TRUE((*rw)->truncate(48).ok());
  auto ro = tfs.open("d/1.wal", OpenMode::kRead);
  ASSERT_TRUE(ro.has_value());
  ASSERT_TRUE(tfs.unlink("d/1.wal").ok());

  const std::vector<std::string> expected = {
      "mkdir d",
      "sync_dir .",
      "open d/1.wal.tmp create_excl",
      "write d/1.wal.tmp 0 48",
      "sync_all d/1.wal.tmp",
      "rename d/1.wal.tmp d/1.wal",
      "sync_dir d",
      "open d/1.wal read_write",
      "write d/1.wal 48 16",
      "sync_data d/1.wal",
      "truncate d/1.wal 48",
      "open d/1.wal read",
      "unlink d/1.wal",
  };
  EXPECT_EQ(tfs.trace(), expected);
  EXPECT_EQ(tfs.op_count(), expected.size());
  tfs.clear_trace();
  EXPECT_TRUE(tfs.trace().empty());
  EXPECT_EQ(tfs.op_count(), expected.size());
}

TEST(UT_CRASHFS, UnsyncedWriteLost) {
  const auto payload = to_bytes("0123456789abcdef0123456789abcdef");
  bool saw_empty = false;
  bool saw_partial = false;
  bool saw_complete = false;
  for (uint64_t seed = 1; seed <= 256; ++seed) {
    CrashFs fs(seed);
    auto f = fs.open("a.wal", OpenMode::kCreateExcl);
    ASSERT_TRUE(f.has_value());
    ASSERT_TRUE(fs.sync_dir(".").ok());
    ASSERT_TRUE((*f)->write_at(0, payload).has_value());
    EXPECT_TRUE(fs.durable_bytes("a.wal")->empty());
    fs.crash(CrashMode::kPrefix);
    const auto after = read_whole_file(fs, "a.wal");
    ASSERT_LE(after.size(), payload.size());
    EXPECT_TRUE(std::equal(after.begin(), after.end(), payload.begin()));
    saw_empty = saw_empty || after.empty();
    saw_partial = saw_partial || (!after.empty() && after.size() < payload.size());
    saw_complete = saw_complete || after == payload;
  }
  EXPECT_TRUE(saw_empty);
  EXPECT_TRUE(saw_partial);
  EXPECT_TRUE(saw_complete);
  verify_zero_tail_and_random_pages();
  verify_crash_point_and_faults();
}

TEST(UT_CRASHFS, UnsyncedTruncateCanSurvive) {
  const auto payload = to_bytes("header-and-tail");
  const auto truncated = to_bytes("header");
  bool saw_original = false;
  bool saw_truncated = false;
  for (uint64_t seed = 1; seed <= 16; ++seed) {
    CrashFs fs(seed);
    auto file = fs.open("a.wal", OpenMode::kCreateExcl);
    ASSERT_TRUE(file.has_value());
    ASSERT_TRUE(fs.sync_dir(".").ok());
    ASSERT_TRUE(write_all(**file, 0, payload).ok());
    ASSERT_TRUE((*file)->sync_all().ok());
    ASSERT_TRUE((*file)->truncate(truncated.size()).ok());

    fs.crash(CrashMode::kPrefix);
    const auto after = read_whole_file(fs, "a.wal");
    EXPECT_TRUE(after == payload || after == truncated);
    saw_original = saw_original || after == payload;
    saw_truncated = saw_truncated || after == truncated;
  }
  EXPECT_TRUE(saw_original);
  EXPECT_TRUE(saw_truncated);
}

TEST(UT_CRASHFS, SyncedWriteKept) {
  CrashFs fs(7);
  const auto part1 = to_bytes("header-bytes-001");
  const auto part2 = to_bytes("appended-record-002");
  auto f = fs.open("seg.wal", OpenMode::kCreateExcl);
  ASSERT_TRUE(f.has_value());
  ASSERT_TRUE((*f)->write_at(0, part1).has_value());
  ASSERT_TRUE((*f)->sync_all().ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());
  ASSERT_TRUE((*f)->write_at(part1.size(), part2).has_value());
  ASSERT_TRUE((*f)->sync_data().ok());

  std::vector<std::byte> expected = part1;
  expected.insert(expected.end(), part2.begin(), part2.end());
  EXPECT_EQ(*fs.durable_bytes("seg.wal"), expected);
  fs.crash(CrashMode::kPrefix);
  EXPECT_EQ(read_whole_file(fs, "seg.wal"), expected);

  auto rw = fs.open("seg.wal", OpenMode::kReadWrite);
  ASSERT_TRUE(rw.has_value());
  ASSERT_TRUE((*rw)->truncate(10).ok());
  ASSERT_TRUE((*rw)->sync_data().ok());
  fs.crash();
  EXPECT_EQ(read_whole_file(fs, "seg.wal"), to_bytes("header-byt"));

  auto ro = fs.open("seg.wal", OpenMode::kRead);
  ASSERT_TRUE(ro.has_value());
  EXPECT_EQ((*ro)->write_at(0, to_bytes("x")).error().code, Code::kIoError);
  EXPECT_EQ((*ro)->truncate(0).code, Code::kIoError);
  EXPECT_EQ(fs.open("missing", OpenMode::kRead).error().code, Code::kNotFound);
  EXPECT_EQ(fs.open("missing", OpenMode::kReadWrite).error().code, Code::kNotFound);

  verify_stall_sync_gate_and_locks();
}

TEST(UT_CRASHFS, RenameWithoutDirSyncReverts) {
  CrashFs fs(19);
  const auto data = to_bytes("original-content");
  auto f = fs.open("a.tmp", OpenMode::kCreateExcl);
  ASSERT_TRUE(f.has_value());
  ASSERT_TRUE((*f)->write_at(0, data).has_value());
  ASSERT_TRUE((*f)->sync_all().ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());

  ASSERT_TRUE(fs.rename("a.tmp", "a.wal").ok());
  EXPECT_TRUE(*fs.exists("a.wal"));
  EXPECT_FALSE(*fs.exists("a.tmp"));
  fs.crash();
  EXPECT_TRUE(*fs.exists("a.tmp"));
  EXPECT_FALSE(*fs.exists("a.wal"));
  EXPECT_EQ(read_whole_file(fs, "a.tmp"), data);

  ASSERT_TRUE(fs.rename("a.tmp", "a.wal").ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());
  fs.crash();
  EXPECT_FALSE(*fs.exists("a.tmp"));
  EXPECT_TRUE(*fs.exists("a.wal"));
  EXPECT_EQ(read_whole_file(fs, "a.wal"), data);

  ASSERT_TRUE(fs.unlink("a.wal").ok());
  fs.crash();
  EXPECT_TRUE(*fs.exists("a.wal"));
  ASSERT_TRUE(fs.unlink("a.wal").ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());
  fs.crash();
  EXPECT_FALSE(*fs.exists("a.wal"));

  ASSERT_TRUE(fs.mkdir("dir").ok());
  ASSERT_TRUE(fs.open("./dir//b.wal", OpenMode::kCreateExcl).has_value());
  ASSERT_TRUE(fs.open("dir/a.wal", OpenMode::kCreateExcl).has_value());
  const std::vector<std::string> expected_list = {"a.wal", "b.wal"};
  EXPECT_EQ(*fs.list("dir"), expected_list);

  verify_trace_and_dir_semantics();
}

TEST(UT_CRASHFS, SeedDeterminism) {
  const auto run_scenario = [](uint64_t seed, CrashMode mode) {
    CrashFs fs(seed);
    EXPECT_TRUE(fs.mkdir("d").ok());
    EXPECT_TRUE(fs.sync_dir(".").ok());
    auto f = fs.open("d/1.wal", OpenMode::kCreateExcl);
    EXPECT_TRUE(f.has_value());
    EXPECT_TRUE(fs.sync_dir("d").ok());
    std::vector<std::byte> big(16384, std::byte{0x5A});
    EXPECT_TRUE((*f)->write_at(0, big).has_value());
    fs.crash(mode);
    return std::make_tuple(read_whole_file(fs, "d/1.wal"), fs.trace(), fs.op_count());
  };

  for (CrashMode mode : {CrashMode::kPrefix, CrashMode::kZeroTail, CrashMode::kRandomSubsetPages}) {
    for (uint64_t seed : {1ULL, 42ULL, 1337ULL}) {
      EXPECT_EQ(run_scenario(seed, mode), run_scenario(seed, mode));
    }
  }
}

}  // namespace
}  // namespace vesta::fs
