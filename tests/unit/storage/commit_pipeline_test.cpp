// commit_pipeline_test: retry handling, tombstones, publication and limits in the commit path
#include <gtest/gtest.h>

#include <vector>

#include "support/commit_harness.h"

namespace vesta::storage {
namespace {

using Kind = session::Mutation::Kind;
using Reply = Result<session::MutationResult>;

struct Rig {
  Rig() : fs(5) {
    test::make_dir(fs);
    options = test::manual_options(clock, 64ULL << 20, 16);
    auto opened = Engine::open(fs, options);
    EXPECT_TRUE(opened);
    engine = std::move(*opened);
  }

  Reply run(session::Mutation m) {
    std::optional<Reply> out;
    engine->submit(std::move(m), [&](Reply r) { out = std::move(r); });
    while (engine->step_batch()) {
    }
    return std::move(*out);
  }

  fs::CrashFs fs;
  FakeClock clock;
  storage::Options options;
  std::unique_ptr<Engine> engine;
};

TEST(CommitPipeline, PublishesRootOnlyAfterStep) {
  Rig rig;
  std::optional<Reply> reply;
  rig.engine->submit(test::make_mutation(Kind::kCreate, "s", 0, 1), [&](Reply r) { reply = r; });
  EXPECT_TRUE(rig.engine->root()->sessions->empty());
  EXPECT_EQ(rig.engine->root()->last_seq, 0U);
  ASSERT_TRUE(rig.engine->step_batch());
  ASSERT_TRUE(reply && *reply);
  EXPECT_EQ(rig.engine->root()->sessions->size(), 1U);
  EXPECT_EQ(rig.engine->root()->last_seq, 1U);
  EXPECT_EQ((*reply)->version, 1U);
  EXPECT_EQ((*reply)->wal_seq, 1U);
}

TEST(CommitPipeline, RetryReturnsOriginalResultWithoutNewRecord) {
  Rig rig;
  const auto first = rig.run(test::make_mutation(Kind::kCreate, "s", 0, 1));
  ASSERT_TRUE(first);
  rig.fs.clear_trace();
  const auto again = rig.run(test::make_mutation(Kind::kCreate, "s", 0, 1));
  ASSERT_TRUE(again);
  EXPECT_EQ(again->version, first->version);
  EXPECT_EQ(again->wal_seq, first->wal_seq);
  EXPECT_TRUE(rig.fs.trace().empty());
}

TEST(CommitPipeline, SameBatchRetryJoinsStagedResult) {
  Rig rig;
  std::vector<Reply> replies;
  for (int i = 0; i < 2; ++i) {
    rig.engine->submit(test::make_mutation(Kind::kCreate, "s", 0, 1),
                       [&](Reply r) { replies.push_back(std::move(r)); });
  }
  while (rig.engine->step_batch()) {
  }
  ASSERT_EQ(replies.size(), 2U);
  ASSERT_TRUE(replies[0] && replies[1]);
  EXPECT_EQ(replies[0]->wal_seq, replies[1]->wal_seq);
  rig.fs.crash();
  EXPECT_EQ(test::recover(rig.fs).size(), 1U);
}

TEST(CommitPipeline, ReusedOperationIdIsRejected) {
  Rig rig;
  ASSERT_TRUE(rig.run(test::make_mutation(Kind::kCreate, "s", 0, 1)));
  auto other = test::make_mutation(Kind::kCreate, "t2", 0, 1);
  other.request_fingerprint[31] = std::byte{9};
  const auto reply = rig.run(std::move(other));
  ASSERT_FALSE(reply);
  EXPECT_EQ(reply.error().code, Code::kOpIdReused);
}

TEST(CommitPipeline, DeleteLeavesTombstoneAndConsumesVersion) {
  Rig rig;
  ASSERT_TRUE(rig.run(test::make_mutation(Kind::kCreate, "s", 0, 1)));
  const auto deleted = rig.run(test::make_mutation(Kind::kDelete, "s", 1, 2));
  ASSERT_TRUE(deleted);
  EXPECT_EQ(deleted->version, 2U);
  EXPECT_EQ(rig.run(test::make_mutation(Kind::kCreate, "s", 0, 3)).error().code,
            Code::kAlreadyExists);
  EXPECT_EQ(rig.run(test::make_mutation(Kind::kCommit, "s", 2, 4)).error().code,
            Code::kNotFound);
}

TEST(CommitPipeline, FailedApplyConsumesNoSequence) {
  Rig rig;
  ASSERT_TRUE(rig.run(test::make_mutation(Kind::kCreate, "s", 0, 1)));
  const auto conflict = rig.run(test::make_mutation(Kind::kCommit, "s", 7, 2));
  ASSERT_FALSE(conflict);
  EXPECT_EQ(conflict.error().code, Code::kVersionConflict);
  EXPECT_EQ(conflict.error().current_version, 1U);
  const auto next = rig.run(test::make_mutation(Kind::kCommit, "s", 1, 3));
  ASSERT_TRUE(next);
  EXPECT_EQ(next->wal_seq, 2U);
}

TEST(CommitPipeline, OversizedRecordIsRejectedBeforeAppend) {
  Rig rig;
  rig.engine.reset();
  rig.options.limits.max_record_bytes = 400;
  auto fresh = fs::CrashFs(6);
  test::make_dir(fresh);
  auto opened = Engine::open(fresh, rig.options);
  ASSERT_TRUE(opened);
  std::optional<Reply> reply;
  (*opened)->submit(test::make_mutation(Kind::kCreate, "s", 0, 1), [&](Reply r) { reply = r; });
  ASSERT_TRUE((*opened)->step_batch());
  ASSERT_TRUE(reply && *reply);
  (*opened)->submit(test::make_mutation(Kind::kCommit, "s", 1, 2, std::string(800, 'x')),
                    [&](Reply r) { reply = r; });
  ASSERT_TRUE((*opened)->step_batch());
  ASSERT_FALSE(*reply);
  EXPECT_EQ((*reply).error().code, Code::kLimitExceeded);
  EXPECT_TRUE((*opened)->write_path_open());
}

}
}
