// inv3_blob_test: verify blob dependencies survive directory-loss crashes
#include <gtest/gtest.h>

#include "vesta/fs/crash_fs.h"
#include "vesta/storage/manifest.h"
#include "vesta/storage/root.h"
#include "vesta/wal/segment_reader.h"
#include "vesta/wal/segment_writer.h"

#include <algorithm>

import vesta.storage.blob_store;

namespace vesta::storage {
namespace {

inline constexpr std::string_view kBlobData = "abc";
inline constexpr std::string_view kBlobName =
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

inline std::string blob_path(unsigned tenant) {
  return "./blobs/" + std::to_string(tenant) + "/ba/" + std::string(kBlobName);
}

inline std::span<const std::byte> blob_bytes() {
  return std::as_bytes(std::span(kBlobData));
}

struct BlobFixture {
  fs::CrashFs fs{42};
  Manifest manifest;
  BlobStore::Time now{};
  bool open = true;
  BlobStore blobs{fs, ".", manifest, std::chrono::seconds(10), [&] { return now; },
                  [&] { return open; }, [&] { open = false; },
                  [](fs::Fs& fs, const std::string& dir, const Manifest& manifest) {
                    const auto& tenant = manifest.tenant_dirs.back();
                    return fs::atomic_publish(fs, dir, "manifest", std::as_bytes(std::span(tenant)));
                  }};
};

void expect_sync_failure(fs::FaultKind fault, uint64_t index, std::string_view trace_entry) {
  BlobFixture fixture;
  fixture.fs.inject(fault, index);
  const auto token = fixture.blobs.begin_commit();
  const auto ref = fixture.blobs.stage(token, "../tenant", blob_bytes());
  ASSERT_FALSE(ref.has_value());
  EXPECT_EQ(ref.error().code, Code::kIoError);
  EXPECT_FALSE(fixture.open);
  const auto trace = fixture.fs.trace();
  ASSERT_FALSE(trace.empty());
  EXPECT_EQ(trace.back(), trace_entry);
  EXPECT_EQ(fixture.blobs.sweep().code, Code::kUnavailable);
  EXPECT_EQ(fixture.fs.trace(), trace);
}

TEST(INV_3, BlobBeforeWal) {
  BlobFixture fixture;
  auto& fs = fixture.fs;
  auto& blobs = fixture.blobs;
  const auto token = blobs.begin_commit();
  const auto ref = blobs.stage(token, "../tenant", blob_bytes());
  ASSERT_TRUE(ref.has_value());
  EXPECT_EQ(ref->length, 3U);
  auto trace = fs.trace();
  const auto manifest = std::ranges::find(trace, "rename manifest.tmp manifest");
  const auto first_dir = std::ranges::find(trace, "mkdir blobs");
  ASSERT_NE(manifest, trace.end());
  ASSERT_NE(first_dir, trace.end());
  EXPECT_LT(manifest, first_dir);
  EXPECT_EQ(trace.back(), "sync_dir blobs/0/ba");
  const auto manifest_sync = std::ranges::find(trace, "sync_all manifest.tmp");
  const auto blob_sync =
      std::ranges::find(trace, "sync_all blobs/0/ba/" + std::string(kBlobName) + ".tmp");
  ASSERT_NE(manifest_sync, trace.end());
  ASSERT_NE(blob_sync, trace.end());
  expect_sync_failure(fs::FaultKind::kSyncEio, manifest_sync - trace.begin(), *manifest_sync);
  expect_sync_failure(fs::FaultKind::kSyncEio, blob_sync - trace.begin(), *blob_sync);
  expect_sync_failure(fs::FaultKind::kDirSyncEio, trace.size() - 1, trace.back());

  auto writer = wal::SegmentWriter::create(fs, ".", wal::SegmentHeader{});
  ASSERT_TRUE(writer.has_value());
  const std::string payload(reinterpret_cast<const char*>(ref->sha256.data()), ref->sha256.size());
  ASSERT_TRUE(writer->append(wal::encode_record(wal::RecordHeader{.seq = 1}, payload)).ok());
  ASSERT_TRUE(writer->sync().ok());
  fs.crash();

  const auto replay = wal::read_segments(fs, ".", 1, 1, {}, 4U << 20);
  ASSERT_TRUE(replay.has_value());
  ASSERT_EQ(replay->items.size(), 1U);
  EXPECT_EQ(replay->items.front().payload, payload);
  const auto durable = fs.durable_bytes(blob_path(0));
  ASSERT_TRUE(durable.has_value());
  EXPECT_TRUE(std::ranges::equal(*durable, blob_bytes()));
  EXPECT_TRUE(fs.durable_bytes("manifest").has_value());
}


}
}
