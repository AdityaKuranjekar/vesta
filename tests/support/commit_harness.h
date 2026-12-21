// commit_harness: shared workload, engine setup and replay helpers for commit-path tests
#pragma once

#include <algorithm>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "support/oracle.h"
#include "vesta/fs/crash_fs.h"
#include "vesta/storage/engine.h"
#include "vesta/wal/segment_reader.h"

namespace vesta::test {

inline session::Mutation make_mutation(session::Mutation::Kind kind, const std::string& session,
                                       uint64_t expected_version, uint64_t op_number,
                                       const std::string& value = "v") {
  session::Mutation m;
  m.kind = kind;
  m.tenant = "t";
  m.session = session;
  m.expected_version = expected_version;
  std::memcpy(m.op_id.data(), &op_number, sizeof(op_number));
  std::memcpy(m.request_fingerprint.data(), &op_number, sizeof(op_number));
  if (kind == session::Mutation::Kind::kCommit) {
    m.patches.push_back(session::Patch{session::Patch::Kind::kSet, "k", session::Item{value}});
  }
  return m;
}

inline storage::Options manual_options(Clock& clock, uint64_t segment_max_bytes = 64ULL << 20,
                                       uint32_t batch = 5) {
  storage::Options options;
  options.dir = "w";
  options.clock = &clock;
  options.manual_writer = true;
  options.batch_max_records = batch;
  options.segment_max_bytes = segment_max_bytes;
  return options;
}

inline std::vector<session::Mutation> random_workload(uint64_t seed, size_t count) {
  std::mt19937_64 rng(seed);
  constexpr size_t kSessions = 6;
  std::vector<uint64_t> versions(kSessions, 0);
  std::vector<session::Mutation> out;
  for (size_t i = 0; i < count; ++i) {
    const size_t s = i < kSessions ? i : rng() % kSessions;
    const auto kind = i < kSessions ? session::Mutation::Kind::kCreate
                                    : session::Mutation::Kind::kCommit;
    out.push_back(make_mutation(kind, "s" + std::to_string(s), versions[s], 1000 * seed + i + 1,
                                std::to_string(rng() % 100000)));
    ++versions[s];
  }
  return out;
}

inline void make_dir(fs::CrashFs& fs) {
  EXPECT_TRUE(fs.mkdir("w").ok());
  EXPECT_TRUE(fs.sync_dir(".").ok());
}

inline std::vector<RecoveredOp> recover(fs::CrashFs& fs, const std::string& dir = "w") {
  std::vector<RecoveredOp> out;
  auto file = fs.open(dir + "/1.wal", fs::OpenMode::kRead);
  if (!file) {
    return out;
  }
  std::array<std::byte, wal::kSegHeaderLen> raw{};
  auto n = (*file)->read_at(0, raw);
  if (!n || *n != raw.size()) {
    return out;
  }
  auto header = wal::decode_segment_header(raw);
  if (!header) {
    return out;
  }
  auto replay = wal::read_segments(fs, dir, 1, 1, header->store_uuid, 4U << 20);
  if (!replay) {
    ADD_FAILURE() << "replay failed: " << replay.error().msg;
    return out;
  }
  for (const auto& item : replay->items) {
    auto entry = session::decode_wal_payload(item.payload);
    if (!entry) {
      ADD_FAILURE() << "payload decode failed";
      continue;
    }
    out.push_back(RecoveredOp{item.hdr.op_id, entry->r.version, item.hdr.seq});
  }
  return out;
}

}
