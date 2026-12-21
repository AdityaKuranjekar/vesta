// inv9_test: tail versus corruption classification and recovery repair
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

#include "vesta/fs/crash_fs.h"
#include "vesta/storage/manifest.h"
#include "storage/recovery.h"
#include "vesta/wal/segment_reader.h"
#include "vesta/wal/segment_writer.h"

namespace {

using namespace vesta;

const std::string kStore = "store";
const std::string kWal = "store/wal";

class Store {
 public:
  explicit Store(uint64_t seed) : disk(seed) {
    uuid[0] = std::byte{0x77};
    EXPECT_TRUE(storage::format_store(disk, kStore, uuid).ok());
    auto writer = wal::SegmentWriter::resume(disk, kWal + "/1.wal", {uuid, 1, 1}, wal::kSegHeaderLen, 1);
    EXPECT_TRUE(writer);
    active.emplace(std::move(*writer));
  }

  session::Mutation mutation(uint64_t seq, std::optional<session::Item> item = std::nullopt) {
    session::Mutation m;
    m.tenant = "tenant";
    m.session = "session";
    m.expected_version = seq - 1;
    m.op_id[0] = static_cast<std::byte>(seq);
    if (seq > 1) {
      m.kind = session::Mutation::Kind::kCommit;
      m.patches.push_back({session::Patch::Kind::kAppend, "data",
                           item ? *item : session::Item{"value-" + std::to_string(seq)}});
    }
    return m;
  }

  Status append(uint64_t seq, bool sync = true, std::optional<session::Item> item = std::nullopt) {
    const auto m = mutation(seq, item);
    const auto record = wal::encode_record({.seq = seq, .op_id = m.op_id},
                                           session::encode_wal_payload(m, {seq, seq}, 100));
    if (auto status = active->append(record); !status.ok()) return status;
    return sync ? active->sync() : Status{};
  }

  Status rotate(uint64_t next_first) {
    if (auto status = active->seal(); !status.ok()) return status;
    auto next = wal::SegmentWriter::create(disk, kWal, {uuid, next_first, 1});
    if (!next) return next.error();
    active.emplace(std::move(*next));
    return disk.sync_dir(kWal);
  }

  Result<storage::RecoveredStore> recover() {
    disk.crash();
    return storage::recover_store(disk, kStore, {});
  }

  uint64_t file_size(const std::string& path) {
    auto file = disk.open(path, fs::OpenMode::kRead);
    return (*file)->size().value();
  }

  Status truncate(const std::string& path, uint64_t size) {
    auto file = disk.open(path, fs::OpenMode::kReadWrite);
    if (!file) return file.error();
    if (auto status = (*file)->truncate(size); !status.ok()) return status;
    return (*file)->sync_all();
  }

  fs::CrashFs disk;
  std::array<std::byte, 16> uuid{};
  std::optional<wal::SegmentWriter> active;
};

uint64_t version_of(const storage::RecoveredStore& recovered) {
  return recovered.root->sessions->at({"tenant", "session"})->versions.back()->version;
}

}

TEST(INV_9, CutEveryOffsetActive) {
  Store probe(1);
  ASSERT_TRUE(probe.append(1).ok());
  ASSERT_TRUE(probe.append(2).ok());
  const auto boundary = probe.file_size(kWal + "/1.wal");
  ASSERT_TRUE(probe.append(3).ok());
  const auto full = probe.file_size(kWal + "/1.wal");
  ASSERT_GT(full, boundary);

  for (uint64_t cut = boundary; cut <= full; ++cut) {
    SCOPED_TRACE(cut);
    Store store(1);
    ASSERT_TRUE(store.append(1).ok());
    ASSERT_TRUE(store.append(2).ok());
    ASSERT_TRUE(store.append(3).ok());
    ASSERT_TRUE(store.truncate(kWal + "/1.wal", cut).ok());
    const auto recovered = store.recover();
    ASSERT_TRUE(recovered) << recovered.error().msg;
    EXPECT_EQ(version_of(*recovered), cut == full ? 3u : 2u);
    EXPECT_EQ(recovered->repaired_tail, cut != full && cut != boundary);
    EXPECT_EQ(recovered->next_seq, cut == full ? 4u : 3u);
    EXPECT_EQ(store.file_size(kWal + "/1.wal"), cut == full ? full : boundary);
    const auto again = store.recover();
    ASSERT_TRUE(again) << again.error().msg;
    EXPECT_FALSE(again->repaired_tail);
    EXPECT_EQ(version_of(*again), version_of(*recovered));
  }

  for (uint64_t cut = 0; cut < wal::kSegHeaderLen; ++cut) {
    SCOPED_TRACE(cut);
    Store store(2);
    ASSERT_TRUE(store.truncate(kWal + "/1.wal", cut).ok());
    const auto recovered = store.recover();
    ASSERT_FALSE(recovered);
    EXPECT_EQ(recovered.error().code, Code::kCorruption);
  }
}

TEST(INV_9, CorruptionStops) {
  {
    Store store(3);
    for (uint64_t seq = 1; seq <= 2; ++seq) ASSERT_TRUE(store.append(seq).ok());
    ASSERT_TRUE(store.rotate(3).ok());
    ASSERT_TRUE(store.append(3).ok());
    const auto sealed = store.file_size(kWal + "/1.wal");
    ASSERT_TRUE(store.truncate(kWal + "/1.wal", sealed - 1).ok());
    const auto recovered = store.recover();
    ASSERT_FALSE(recovered);
    EXPECT_EQ(recovered.error().code, Code::kCorruption);
  }
  {
    Store store(4);
    for (uint64_t seq = 1; seq <= 3; ++seq) ASSERT_TRUE(store.append(seq).ok());
    auto file = store.disk.open(kWal + "/1.wal", fs::OpenMode::kReadWrite);
    ASSERT_TRUE(file);
    std::array<std::byte, 1> byte{};
    const uint64_t offset = wal::kSegHeaderLen + 60;
    ASSERT_TRUE((*file)->read_at(offset, byte));
    byte[0] ^= std::byte{1};
    ASSERT_TRUE(fs::write_all(**file, offset, byte).ok());
    ASSERT_TRUE((*file)->sync_all().ok());
    const auto recovered = store.recover();
    ASSERT_FALSE(recovered);
    EXPECT_EQ(recovered.error().code, Code::kCorruption);
  }
  {
    Store store(5);
    ASSERT_TRUE(store.append(1).ok());
    ASSERT_TRUE(store.rotate(2).ok());
    ASSERT_TRUE(store.append(2).ok());
    ASSERT_TRUE(store.rotate(3).ok());
    ASSERT_TRUE(store.append(3).ok());
    ASSERT_TRUE(store.disk.unlink(kWal + "/2.wal").ok());
    ASSERT_TRUE(store.disk.sync_dir(kWal).ok());
    const auto recovered = store.recover();
    ASSERT_FALSE(recovered);
    EXPECT_EQ(recovered.error().code, Code::kCorruption);
  }
  {
    Store store(6);
    ASSERT_TRUE(store.append(1).ok());
    auto manifest = storage::Manifest::load(store.disk, kStore);
    ASSERT_TRUE(manifest);
    manifest->epoch = 2;
    ASSERT_TRUE(storage::Manifest::publish(store.disk, kStore, *manifest).ok());
    const auto recovered = store.recover();
    ASSERT_FALSE(recovered);
    EXPECT_EQ(recovered.error().code, Code::kCorruption);
  }
  {
    Store store(7);
    session::BlobRef ref;
    ref.sha256[0] = std::byte{0xab};
    ref.length = 20000;
    ASSERT_TRUE(store.append(1).ok());
    ASSERT_TRUE(store.append(2, true, session::Item{ref}).ok());
    auto manifest = storage::Manifest::load(store.disk, kStore);
    ASSERT_TRUE(manifest);
    manifest->tenant_dirs.push_back("tenant");
    ASSERT_TRUE(storage::Manifest::publish(store.disk, kStore, *manifest).ok());
    auto missing = store.recover();
    ASSERT_FALSE(missing);
    EXPECT_EQ(missing.error().code, Code::kCorruption);

    const std::string tenant_dir = "store/blobs/0";
    const std::string shard = tenant_dir + "/ab";
    ASSERT_TRUE(store.disk.mkdir(tenant_dir).ok());
    ASSERT_TRUE(store.disk.mkdir(shard).ok());
    ASSERT_TRUE(store.disk.sync_dir("store/blobs").ok());
    ASSERT_TRUE(store.disk.sync_dir(tenant_dir).ok());
    const std::string path = shard + "/ab" + std::string(62, '0');
    auto file = store.disk.open(path, fs::OpenMode::kCreateExcl);
    ASSERT_TRUE(file);
    const std::vector<std::byte> shorter(19999, std::byte{1});
    ASSERT_TRUE(fs::write_all(**file, 0, shorter).ok());
    ASSERT_TRUE((*file)->sync_all().ok());
    ASSERT_TRUE(store.disk.sync_dir(shard).ok());
    auto wrong = store.recover();
    ASSERT_FALSE(wrong);
    EXPECT_EQ(wrong.error().code, Code::kCorruption);

    ASSERT_TRUE(fs::write_all(**file, 19999, std::vector<std::byte>(1, std::byte{1})).ok());
    ASSERT_TRUE((*file)->sync_all().ok());
    const auto fine = store.recover();
    ASSERT_TRUE(fine) << fine.error().msg;
    EXPECT_EQ(version_of(*fine), 2u);
  }
  {
    Store store(8);
    ASSERT_TRUE(store.append(1).ok());
    ASSERT_TRUE(store.disk.unlink(kStore + "/MANIFEST").ok());
    ASSERT_TRUE(store.disk.sync_dir(kStore).ok());
    const auto recovered = store.recover();
    ASSERT_FALSE(recovered);
    EXPECT_EQ(recovered.error().code, Code::kCorruption);
  }
}

TEST(INV_1, RecoveryResyncs) {
  Store store(9);
  ASSERT_TRUE(store.append(1).ok());
  ASSERT_TRUE(store.append(2).ok());
  ASSERT_TRUE(store.append(3, false).ok());
  const auto first = store.recover();
  ASSERT_TRUE(first) << first.error().msg;
  const auto recovered_version = version_of(*first);
  EXPECT_GE(recovered_version, 2u);
  EXPECT_LE(recovered_version, 3u);
  const auto second = store.recover();
  ASSERT_TRUE(second) << second.error().msg;
  EXPECT_EQ(version_of(*second), recovered_version);
  EXPECT_FALSE(second->repaired_tail);
}

TEST(INV_10, ReplayOnce) {
  Store store(10);
  for (uint64_t seq = 1; seq <= 4; ++seq) ASSERT_TRUE(store.append(seq).ok());
  const auto first = store.recover();
  ASSERT_TRUE(first) << first.error().msg;
  const auto second = store.recover();
  ASSERT_TRUE(second) << second.error().msg;
  EXPECT_EQ(version_of(*first), 4u);
  EXPECT_EQ(version_of(*second), 4u);
  EXPECT_EQ(first->root->sessions->at({"tenant", "session"})->versions.back()->state.at("data").size(), 3u);
  EXPECT_EQ(second->root->sessions->at({"tenant", "session"})->versions.back()->state.at("data").size(), 3u);
  EXPECT_EQ(second->next_seq, 5u);
}
