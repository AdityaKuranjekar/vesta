// inv11_test: verify deduplication and all GC reachability barriers
#include <gtest/gtest.h>

#include "vesta/fs/crash_fs.h"
#include "vesta/storage/manifest.h"
#include "vesta/storage/root.h"

#include <thread>

import vesta.storage.blob_store;

namespace vesta::storage {
namespace {

using namespace std::chrono_literals;
inline constexpr std::string_view kBlobData = "abc";
inline constexpr std::string_view kBlobName =
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

inline std::string blob_path(unsigned tenant) {
  return "./blobs/" + std::to_string(tenant) + "/ba/" + std::string(kBlobName);
}

inline std::span<const std::byte> blob_bytes() {
  return std::as_bytes(std::span(kBlobData));
}

class BlobFixture : public testing::Test {
 protected:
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

using INV_11 = BlobFixture;

TEST_F(INV_11, TenantLocalDedup) {
  const auto token = blobs.begin_commit();
  const auto a = blobs.stage(token, "../first", blob_bytes());
  ASSERT_TRUE(a.has_value());
  const auto trace = fs.trace();
  const auto same = blobs.stage(token, "../first", blob_bytes());
  ASSERT_TRUE(same.has_value());
  const auto reused = fs.trace();
  ASSERT_EQ(reused.size(), trace.size() + 2);
  EXPECT_TRUE(reused[trace.size()].starts_with("open blobs/0/ba/"));
  EXPECT_EQ(reused.back(), "sync_dir blobs/0/ba");
  const auto b = blobs.stage(token, "second", blob_bytes());
  ASSERT_TRUE(b.has_value());
  EXPECT_EQ(a->sha256, b->sha256);
  EXPECT_TRUE(*fs.exists(blob_path(0)));
  EXPECT_TRUE(*fs.exists(blob_path(1)));
}

TEST_F(INV_11, RaceSweep) {
  const auto initial = blobs.begin_commit();
  ASSERT_TRUE(blobs.stage(initial, "tenant", blob_bytes()).has_value());
  blobs.abort_commit(initial);
  ASSERT_TRUE(blobs.sweep().ok());

  now += 10s;
  const auto commit = blobs.begin_commit();
  now += 20s;
  ASSERT_TRUE(blobs.sweep().ok());
  EXPECT_TRUE(*fs.exists(blob_path(0)));
  blobs.abort_commit(commit);

  const auto dedup = blobs.begin_commit();
  Result<session::BlobRef> ref;
  std::jthread writer([&] { ref = blobs.stage(dedup, "tenant", blob_bytes()); });
  ASSERT_TRUE(blobs.sweep().ok());
  writer.join();
  ASSERT_TRUE(ref.has_value());
  const auto pin = blobs.pin({{"tenant", ref->sha256}});
  blobs.abort_commit(dedup);
  ASSERT_TRUE(blobs.sweep().ok());
  now += 11s;
  ASSERT_TRUE(blobs.sweep().ok());
  EXPECT_TRUE(*fs.exists(blob_path(0)));
  blobs.unpin(pin);
  ASSERT_TRUE(blobs.sweep().ok());
  fs.crash();
  EXPECT_FALSE(*fs.exists(blob_path(0)));
}

TEST_F(INV_11, PrunedVersionBlobSurvivesCrash) {
  const auto commit = blobs.begin_commit();
  const auto ref = blobs.stage(commit, "tenant", blob_bytes());
  ASSERT_TRUE(ref.has_value());
  auto wal = fs.open("wal", fs::OpenMode::kCreateExcl);
  ASSERT_TRUE(wal.has_value());
  ASSERT_TRUE(fs::write_all(**wal, 0, ref->sha256).ok());
  ASSERT_TRUE((*wal)->sync_all().ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());

  auto version = std::make_shared<session::Version>();
  version->state["key"] = {session::Item{*ref}};
  auto session = std::make_shared<session::SessionState>();
  session->versions.push_back(version);
  auto sessions = std::make_shared<SessionMap>();
  sessions->emplace(Key{"tenant", "session"}, session);
  const Root live{sessions, nullptr, 1};
  blobs.publish_commit(commit, 1, live);
  blobs.publish_commit(blobs.begin_commit(), 2, Root{});
  ASSERT_TRUE(blobs.sweep().ok());
  now += 11s;
  ASSERT_TRUE(blobs.sweep().ok());
  fs.crash();
  const auto durable_wal = fs.durable_bytes("wal");
  ASSERT_TRUE(durable_wal.has_value());
  EXPECT_EQ(durable_wal->size(), ref->sha256.size());
  EXPECT_TRUE(*fs.exists(blob_path(0)));

  ASSERT_TRUE(fs.unlink("wal").ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());
  blobs.publish_snapshot(1, live);
  ASSERT_TRUE(blobs.sweep().ok());
  EXPECT_TRUE(*fs.exists(blob_path(0)));
  blobs.publish_snapshot(2, Root{});
  ASSERT_TRUE(blobs.sweep().ok());
  EXPECT_FALSE(*fs.exists(blob_path(0)));
}

}
}
