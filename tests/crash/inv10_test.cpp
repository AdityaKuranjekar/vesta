// inv10_test: snapshot publication and replay across filesystem crashes
#include <gtest/gtest.h>

#include <algorithm>
#include <tuple>

#include "vesta/fs/crash_fs.h"
#include "vesta/net/json.h"
#include "vesta/storage/manifest.h"
#include "vesta/storage/root.h"
#include "vesta/wal/segment_reader.h"
#include "vesta/wal/segment_writer.h"

namespace vesta::storage {

using SnapshotRetry = std::tuple<std::string, OpId, Fingerprint, session::MutationResult>;

Result<std::string_view> decode_snapshot_envelope(std::span<const std::byte> data);
Status rotate_snapshot_boundary(fs::Fs& fs, const std::string& wal_dir, wal::SegmentWriter& active,
                                uint64_t cut, const std::function<bool()>& write_path_open,
                                const std::function<void()>& close_write_path);
Status publish_snapshot(fs::Fs& fs, const std::string& dir, std::shared_ptr<const Root> root,
                        const Manifest& manifest, std::span<const Key> tombstones,
                        std::span<const SnapshotRetry> retries,
                        const std::function<bool()>& write_path_open,
                        const std::function<void()>& close_write_path);
Status reclaim_snapshot_wal(fs::Fs& fs, const std::string& wal_dir, uint64_t durable_cut,
                            uint64_t retain_from, const std::function<bool()>& write_path_open,
                            const std::function<void()>& close_write_path);
Status publish_manifest(fs::Fs& fs, const std::string& dir, const Manifest& manifest,
                        const std::function<bool()>& write_path_open,
                        const std::function<void()>& close_write_path);

}

namespace {

using namespace vesta;

const std::string kStore = "store";
const std::string kWal = "store/wal";
const std::string kSnapshot = "store/snapshot";
const std::array kTombstones{storage::Key{"tenant", "deleted"}};

class SnapshotCycle {
 public:
  explicit SnapshotCycle(uint64_t seed) : disk(seed) { manifest.uuid[0] = std::byte{0x5a}; }

  Status initialize(const std::string& first, const std::string& second) {
    if (auto status = storage::format_store(disk, kStore, manifest.uuid); !status.ok()) {
      return status;
    }
    auto initial = wal::SegmentWriter::resume(disk, kWal + "/1.wal", {manifest.uuid, 1, 1},
                                              wal::kSegHeaderLen, 1);
    if (!initial) return initial.error();
    active.emplace(std::move(*initial));
    if (auto status = append(1, first); !status.ok()) return status;
    if (auto status = rotate(1); !status.ok()) return status;
    if (auto status = publish(1, {first}); !status.ok()) return status;
    return append(2, second);
  }

  Status run(const std::vector<std::string>& values) {
    if (auto status = rotate(2); !status.ok()) return status;
    if (auto status = append(3, values[2]); !status.ok()) return status;
    suffix_synced = true;
    if (auto status = publish(2, {values[0], values[1]}); !status.ok()) return status;
    return storage::reclaim_snapshot_wal(disk, kWal, 2, 3, open_, close_);
  }

  Status publish(uint64_t cut, const std::vector<std::string>& values) {
    auto version = std::make_shared<session::Version>();
    version->version = cut;
    version->lifecycle = session::Lifecycle::kWaitingTool;
    version->updated_at_ms = 123;
    version->expected_resume_at_ms = 456;
    for (const auto& value : values) version->state["data"].push_back({value});
    session::BlobRef blob;
    blob.sha256[0] = std::byte{0xac};
    blob.length = 7;
    version->state["external"].push_back({blob});
    auto state = std::make_shared<session::SessionState>();
    state->versions.push_back(version);
    state->checkpoints.emplace("pinned", cut);
    auto sessions = std::make_shared<storage::SessionMap>();
    sessions->emplace(storage::Key{"tenant", "session"}, state);
    auto root = std::make_shared<storage::Root>();
    root->last_seq = cut;
    root->sessions = sessions;

    const std::array retries{
        storage::SnapshotRetry{"tenant", {}, {}, {cut, cut}},
        storage::SnapshotRetry{"tenant", {}, {}, {cut, 0}},
    };
    return storage::publish_snapshot(disk, kStore, std::move(root), manifest, kTombstones, retries,
                                     open_, close_);
  }

  Status republish_manifest() {
    return storage::publish_manifest(disk, kStore, manifest, open_, close_);
  }

  fs::CrashFs disk;
  storage::Manifest manifest;
  bool write_path_open = true;
  bool suffix_synced = false;

 private:
  Status append(uint64_t seq, std::string_view value) {
    session::Mutation mutation;
    mutation.tenant = "tenant";
    mutation.session = "session";
    mutation.expected_version = seq - 1;
    mutation.op_id[0] = static_cast<std::byte>(seq);
    if (seq > 1) {
      mutation.kind = session::Mutation::Kind::kCommit;
      mutation.patches.push_back(
          {session::Patch::Kind::kAppend, "data", session::Item{std::string(value)}});
    }
    const auto record = wal::encode_record({.seq = seq, .op_id = mutation.op_id},
                                           session::encode_wal_payload(mutation, {seq, seq}, 123));
    if (auto status = active->append(record); !status.ok()) return status;
    return active->sync();
  }

  Status rotate(uint64_t seq) {
    return storage::rotate_snapshot_boundary(disk, kWal, *active, seq, open_, close_);
  }

  std::optional<wal::SegmentWriter> active;
  const std::function<bool()> open_ = [this] { return write_path_open; };
  const std::function<void()> close_ = [this] { write_path_open = false; };
};

void expect_recovery(SnapshotCycle& cycle, const std::vector<std::string>& oracle,
                     bool cycle_completed) {
  const auto manifest = storage::Manifest::load(cycle.disk, kStore);
  ASSERT_TRUE(manifest) << manifest.error().msg;
  EXPECT_EQ(manifest->uuid, cycle.manifest.uuid);
  EXPECT_EQ(manifest->epoch, cycle.manifest.epoch);

  const auto data = cycle.disk.durable_bytes(kSnapshot);
  ASSERT_TRUE(data) << data.error().msg;
  const auto envelope = storage::decode_snapshot_envelope(*data);
  ASSERT_TRUE(envelope) << envelope.error().msg;
  const auto body = net::parse_strict(*envelope, {});
  ASSERT_TRUE(body) << body.error().msg;
  const auto cut = body->get("cut_seq")->as_u64_string();
  ASSERT_TRUE(cut);
  ASSERT_GE(*cut, 1);
  ASSERT_LE(*cut, 2);
  if (cycle_completed) {
    EXPECT_EQ(*cut, 2);
  }

  const auto& versions = body->get("sessions")->as_array().at(0).get("versions")->as_array();
  const auto& items = versions.at(0).get("state")->get("data")->as_array();
  ASSERT_EQ(items.size(), *cut);
  auto version = std::make_shared<session::Version>();
  version->version = *cut;
  auto& data_items = version->state["data"];
  for (const auto& entry : items) {
    const auto value = entry.get("inline")->as_bytes();
    ASSERT_TRUE(value) << value.error().msg;
    data_items.push_back(
        {std::string(reinterpret_cast<const char*>(value->data()), value->size())});
  }
  session::SessionState recovered;
  recovered.versions.push_back(version);

  const auto replay =
      wal::read_segments(cycle.disk, kWal, *cut + 1, manifest->epoch, manifest->uuid, 4U << 20);
  ASSERT_TRUE(replay) << replay.error().msg;
  for (const auto& entry : replay->items) {
    ASSERT_EQ(entry.hdr.seq, recovered.versions.back()->version + 1);
    const auto decoded = session::decode_wal_payload(entry.payload);
    ASSERT_TRUE(decoded) << decoded.error().msg;
    EXPECT_EQ(decoded->r.wal_seq, entry.hdr.seq);
    const auto next = session::apply(recovered, false, decoded->m, decoded->now_ms, {});
    ASSERT_TRUE(next) << next.error().msg;
    recovered = *next;
    EXPECT_EQ(recovered.versions.back()->version, decoded->r.version);
  }

  const auto& recovered_items = recovered.versions.back()->state.at("data");
  ASSERT_GE(recovered_items.size(), cycle.suffix_synced ? 3u : 2u);
  ASSERT_LE(recovered_items.size(), oracle.size());
  for (size_t i = 0; i < recovered_items.size(); ++i) {
    EXPECT_EQ(std::get<std::string>(recovered_items[i].v), oracle[i]);
  }

  const auto first_segment = cycle.disk.exists(kWal + "/1.wal");
  const auto second_segment = cycle.disk.exists(kWal + "/2.wal");
  ASSERT_TRUE(first_segment);
  ASSERT_TRUE(second_segment);
  if (*cut == 1) {
    EXPECT_TRUE(*second_segment);
  }
  if (cycle_completed) {
    EXPECT_FALSE(*first_segment);
    EXPECT_FALSE(*second_segment);
  }
}

}

TEST(INV_10, EnvelopeGolden) {
  SnapshotCycle cycle(0);
  ASSERT_TRUE(cycle.initialize(std::string("a\0", 2), "later").ok());
  const auto bytes = cycle.disk.durable_bytes(kSnapshot);
  ASSERT_TRUE(bytes) << bytes.error().msg;
  const auto envelope = storage::decode_snapshot_envelope(*bytes);
  ASSERT_TRUE(envelope) << envelope.error().msg;
  constexpr std::string_view expected =
      R"({"store_uuid":"5a000000000000000000000000000000","cut_seq":"1","epoch":"1",)"
      R"("replay_settings":{"k":"8","retry_horizon":"100000","segment_max_bytes":"67108864",)"
      R"("max_record_bytes":"4194304","blob_inline_threshold":"16384"},"sessions":[{"tenant":"tenant",)"
      R"("session":"session","versions":[{"version":"1","lifecycle":"WAITING_TOOL","updated_at":123,)"
      R"("expected_resume_at":456,"state":{"data":[{"inline":"YQA="}],)"
      R"("external":[{"blob":"ac00000000000000000000000000000000000000000000000000000000000000",)"
      R"("length":"7"}]}}],"checkpoints":{"pinned":"1"}}],"tombstones":[{"tenant":"tenant",)"
      R"("session":"deleted"}],"retries":[{"tenant":"tenant","op_id":"00000000000000000000000000000000",)"
      R"("fingerprint":"0000000000000000000000000000000000000000000000000000000000000000",)"
      R"("version":"1","wal_seq":"1"}]})";
  EXPECT_EQ(*envelope, expected);
  auto corrupt = *bytes;
  corrupt[18] ^= std::byte{1};
  EXPECT_FALSE(storage::decode_snapshot_envelope(corrupt));

  const auto manifest = storage::Manifest::load(cycle.disk, kStore);
  ASSERT_TRUE(manifest) << manifest.error().msg;
  EXPECT_EQ(manifest->uuid, cycle.manifest.uuid);
  EXPECT_EQ(manifest->settings.segment_max_bytes, cycle.manifest.settings.segment_max_bytes);
}

TEST(INV_10, CrashAroundEveryStep) {
  constexpr std::array modes{fs::CrashMode::kPrefix, fs::CrashMode::kZeroTail,
                             fs::CrashMode::kRandomSubsetPages};
  for (uint64_t seed = 0; seed < 50; ++seed) {
    SCOPED_TRACE(seed);
    const std::vector<std::string> oracle{std::string(17000 + seed, 'a'),
                                          "second-" + std::to_string(seed),
                                          "third-" + std::to_string(seed)};

    SnapshotCycle baseline(seed);
    ASSERT_TRUE(baseline.initialize(oracle[0], oracle[1]).ok());
    const auto start = baseline.disk.op_count();
    baseline.disk.clear_trace();
    ASSERT_TRUE(baseline.run(oracle).ok());
    const auto operations = baseline.disk.op_count() - start;
    const auto trace = baseline.disk.trace();
    ASSERT_EQ(trace.size(), operations);
    baseline.disk.crash(modes[seed % modes.size()]);
    expect_recovery(baseline, oracle, true);

    for (uint64_t op = 0; op < operations; ++op) {
      SCOPED_TRACE(trace[op]);
      if (trace[op] == "sync_data store/wal/3.wal.tmp") continue;
      SnapshotCycle cycle(seed);
      ASSERT_TRUE(cycle.initialize(oracle[0], oracle[1]).ok());
      cycle.disk.arm_crash_at(cycle.disk.op_count() + op);
      EXPECT_THROW(static_cast<void>(cycle.run(oracle)), fs::CrashPoint);
      cycle.disk.crash(modes[seed % modes.size()]);
      expect_recovery(cycle, oracle, false);

      if (trace[op] == "sync_all store/snapshot.tmp" || trace[op] == "sync_dir store") {
        SnapshotCycle failed(seed);
        ASSERT_TRUE(failed.initialize(oracle[0], oracle[1]).ok());
        const auto fault = trace[op].starts_with("sync_dir") ? fs::FaultKind::kDirSyncEio
                                                             : fs::FaultKind::kSyncEio;
        failed.disk.inject(fault, failed.disk.op_count() + op);
        EXPECT_EQ(failed.run(oracle).code, Code::kIoError);
        EXPECT_FALSE(failed.write_path_open);
        const auto before = failed.disk.op_count();
        EXPECT_EQ(failed.publish(2, {oracle[0], oracle[1]}).code, Code::kUnavailable);
        EXPECT_EQ(failed.disk.op_count(), before);
      }
    }
  }

  SnapshotCycle failed(0);
  ASSERT_TRUE(failed.initialize("one", "two").ok());
  failed.disk.inject(fs::FaultKind::kSyncEio, failed.disk.op_count() + 2);
  EXPECT_EQ(failed.republish_manifest().code, Code::kIoError);
  EXPECT_FALSE(failed.write_path_open);
  failed.disk.crash();
  EXPECT_TRUE(storage::Manifest::load(failed.disk, kStore));
}
