// inv4_test: write path fails closed on every I/O error and never appends afterwards
#include <gtest/gtest.h>

#include <vector>

#include "support/commit_harness.h"

namespace vesta::storage {
namespace {

using Replies = std::vector<Result<session::MutationResult>>;

struct Rig {
  explicit Rig(uint64_t segment_max = 64ULL << 20) : fs(1), clock() {
    test::make_dir(fs);
    options = test::manual_options(clock, segment_max);
  }

  void open() {
    auto opened = Engine::open(fs, options);
    ASSERT_TRUE(opened);
    engine = std::move(*opened);
    base = fs.op_count();
  }

  void submit(session::Mutation m) {
    engine->submit(std::move(m), [this](auto result) { replies.push_back(std::move(result)); });
  }

  fs::CrashFs fs;
  FakeClock clock;
  storage::Options options;
  std::unique_ptr<Engine> engine;
  uint64_t base = 0;
  Replies replies;
};

void expect_closed_after(fs::FaultKind kind, uint64_t offset) {
  Rig rig;
  rig.open();
  rig.fs.inject(kind, rig.base + offset);
  rig.submit(test::make_mutation(session::Mutation::Kind::kCreate, "a", 0, 1));
  rig.submit(test::make_mutation(session::Mutation::Kind::kCreate, "b", 0, 2));
  EXPECT_TRUE(rig.engine->step_batch());
  ASSERT_EQ(rig.replies.size(), 2U);
  for (const auto& reply : rig.replies) {
    ASSERT_FALSE(reply);
    EXPECT_EQ(reply.error().code, Code::kOutcomeUnknown);
  }
  EXPECT_FALSE(rig.engine->write_path_open());
  rig.submit(test::make_mutation(session::Mutation::Kind::kCreate, "c", 0, 3));
  ASSERT_EQ(rig.replies.size(), 3U);
  EXPECT_EQ(rig.replies[2].error().code, Code::kUnavailable);
  const auto ops = rig.fs.op_count();
  EXPECT_FALSE(rig.engine->step_batch());
  EXPECT_EQ(rig.fs.op_count(), ops);
}

TEST(INV_4, ShortWriteRetried) {
  Rig rig;
  rig.open();
  rig.fs.inject(fs::FaultKind::kShortWrite, rig.base);
  rig.submit(test::make_mutation(session::Mutation::Kind::kCreate, "a", 0, 1));
  EXPECT_TRUE(rig.engine->step_batch());
  ASSERT_EQ(rig.replies.size(), 1U);
  ASSERT_TRUE(rig.replies[0]);
  EXPECT_TRUE(rig.engine->write_path_open());
  rig.fs.crash();
  const auto recovered = test::recover(rig.fs);
  ASSERT_EQ(recovered.size(), 1U);
  EXPECT_EQ(recovered[0].seq, 1U);
}

TEST(INV_4, WriteEioClosesPath) { expect_closed_after(fs::FaultKind::kWriteEio, 0); }

TEST(INV_4, SyncEioClosesPath) { expect_closed_after(fs::FaultKind::kSyncEio, 2); }

TEST(INV_4, EnospcClosesPath) { expect_closed_after(fs::FaultKind::kEnospc, 1); }

TEST(INV_4, DirSyncEio) {
  uint64_t hits = 0;
  uint64_t total_ops = 0;
  {
    Rig dry(260);
    dry.open();
    for (uint64_t i = 0; i < 6; ++i) {
      dry.submit(test::make_mutation(session::Mutation::Kind::kCreate, "s" + std::to_string(i),
                                     0, i + 1));
    }
    while (dry.engine->step_batch()) {
    }
    total_ops = dry.fs.op_count();
  }
  for (uint64_t at = 0; at < total_ops; ++at) {
    Rig rig(260);
    rig.open();
    rig.fs.inject(fs::FaultKind::kDirSyncEio, at);
    test::Oracle oracle;
    for (uint64_t i = 0; i < 6; ++i) {
      auto m = test::make_mutation(session::Mutation::Kind::kCreate, "s" + std::to_string(i), 0,
                                   i + 1);
      oracle.inflight(m.op_id);
      const auto op_id = m.op_id;
      rig.engine->submit(std::move(m), [&rig, &oracle, op_id](auto result) {
        if (result) {
          oracle.ack(op_id, result->version, result->wal_seq);
        } else {
          EXPECT_TRUE(result.error().code == Code::kOutcomeUnknown ||
                      result.error().code == Code::kUnavailable);
        }
        rig.replies.push_back(std::move(result));
      });
    }
    while (rig.engine->step_batch()) {
    }
    if (!rig.engine->write_path_open()) {
      ++hits;
      EXPECT_LT(std::ranges::count_if(rig.replies, [](const auto& r) { return r.has_value(); }),
                6);
    }
    rig.fs.crash();
    const auto check = oracle.check(test::recover(rig.fs));
    EXPECT_TRUE(check) << "dir sync fault at op " << at << ": " << check.message;
  }
  EXPECT_GT(hits, 0U);
}

TEST(INV_4, NoAppendAfterError) {
  Rig rig;
  rig.open();
  rig.fs.inject(fs::FaultKind::kSyncEio, rig.base + 1);
  rig.submit(test::make_mutation(session::Mutation::Kind::kCreate, "a", 0, 1));
  EXPECT_TRUE(rig.engine->step_batch());
  rig.fs.clear_trace();
  for (uint64_t i = 2; i < 6; ++i) {
    rig.submit(test::make_mutation(session::Mutation::Kind::kCreate, "x" + std::to_string(i), 0,
                                   i));
  }
  while (rig.engine->step_batch()) {
  }
  EXPECT_TRUE(rig.fs.trace().empty());
  for (size_t i = 1; i < rig.replies.size(); ++i) {
    EXPECT_EQ(rig.replies[i].error().code, Code::kUnavailable);
  }
}

}
}
