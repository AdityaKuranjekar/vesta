// delayed_fs_test: unit tests for DelayedFs read cost under fake and real sleepers
#include "vesta/fs/delayed_fs.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include "vesta/fs/crash_fs.h"

namespace vesta::fs {
namespace {

std::unique_ptr<File> make_file(Fs& fs, size_t n) {
  auto file = fs.open("f", OpenMode::kCreateExcl);
  EXPECT_TRUE(file.has_value());
  std::vector<std::byte> data(n, std::byte{7});
  EXPECT_TRUE(write_all(**file, 0, data).ok());
  return std::move(*file);
}

TEST(UT_DELAYEDFS, SeekPlusBandwidth) {
  CrashFs inner(1);
  int64_t virtual_us = 0;
  DelayedFs fs(inner, DelayModel{8.0, 100.0}, [&](int64_t us) { virtual_us += us; });
  {
    auto f = make_file(inner, 1000);
    ASSERT_NE(f, nullptr);
  }
  auto file = fs.open("f", OpenMode::kRead);
  ASSERT_TRUE(file.has_value());
  std::vector<std::byte> buf(1000);
  auto got = (*file)->read_at(0, buf);
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(*got, 1000U);
  EXPECT_EQ(virtual_us, 18000);
  got = (*file)->read_at(0, std::span<std::byte>(buf).first(200));
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(virtual_us, 18000 + 10000);
}

TEST(UT_DELAYEDFS, WritesAndMetadataAreFree) {
  CrashFs inner(2);
  int64_t virtual_us = 0;
  DelayedFs fs(inner, DelayModel{5.0, 1.0}, [&](int64_t us) { virtual_us += us; });
  auto file = fs.open("w", OpenMode::kCreateExcl);
  ASSERT_TRUE(file.has_value());
  std::vector<std::byte> data(64, std::byte{1});
  EXPECT_TRUE(write_all(**file, 0, data).ok());
  EXPECT_TRUE((*file)->sync_all().ok());
  EXPECT_TRUE(fs.exists("w").value());
  EXPECT_EQ(virtual_us, 0);
}

TEST(UT_DELAYEDFS, ErrorsPassThroughWithoutDelay) {
  CrashFs inner(3);
  int64_t virtual_us = 0;
  DelayedFs fs(inner, DelayModel{5.0, 1.0}, [&](int64_t us) { virtual_us += us; });
  auto file = fs.open("missing", OpenMode::kRead);
  EXPECT_FALSE(file.has_value());
  EXPECT_EQ(virtual_us, 0);
}

TEST(UT_DELAYEDFS, RealSleeperBlocks) {
  CrashFs inner(4);
  {
    auto f = make_file(inner, 10);
    ASSERT_NE(f, nullptr);
  }
  DelayedFs fs(inner, DelayModel{20.0, 1000.0}, [](int64_t us) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
    while (std::chrono::steady_clock::now() < until) {
      std::this_thread::yield();
    }
  });
  auto file = fs.open("f", OpenMode::kRead);
  ASSERT_TRUE(file.has_value());
  std::vector<std::byte> buf(10);
  const auto start = std::chrono::steady_clock::now();
  ASSERT_TRUE((*file)->read_at(0, buf).has_value());
  const auto elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_GE(elapsed, std::chrono::milliseconds(20));
}

}
}
