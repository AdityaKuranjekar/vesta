// engine_test: open, recovery across restart, reads and K-pruning through the engine
#include <gtest/gtest.h>

#include "support/commit_harness.h"
#include "vesta/storage/manifest.h"

namespace vesta::storage {
namespace {

using Kind = session::Mutation::Kind;
using Reply = Result<session::MutationResult>;

Reply run(Engine& engine, session::Mutation m) {
  std::optional<Reply> out;
  engine.submit(std::move(m), [&](Reply r) { out = std::move(r); });
  while (engine.step_batch()) {
  }
  return std::move(*out);
}

TEST(IT_ENGINE, RecoversCommittedStateAfterCrash) {
  fs::CrashFs fs(9);
  std::array<std::byte, 16> uuid{};
  uuid[0] = std::byte{7};
  ASSERT_TRUE(format_store(fs, "s", uuid).ok());
  FakeClock clock;
  auto options = test::manual_options(clock);
  options.dir = "s";
  {
    auto opened = Engine::open(fs, options);
    ASSERT_TRUE(opened) << opened.error().msg;
    auto& engine = **opened;
    ASSERT_TRUE(run(engine, test::make_mutation(Kind::kCreate, "a", 0, 1)));
    for (uint64_t v = 1; v <= 10; ++v) {
      auto r = run(engine, test::make_mutation(Kind::kCommit, "a", v, 1 + v, std::to_string(v)));
      ASSERT_TRUE(r);
      EXPECT_EQ(r->version, v + 1);
    }
  }
  fs.crash();
  auto reopened = Engine::open(fs, options);
  ASSERT_TRUE(reopened);
  auto& engine = **reopened;
  auto head = engine.get("t", "a", std::nullopt, std::nullopt);
  ASSERT_TRUE(head);
  EXPECT_EQ(head->version, 11U);
  EXPECT_EQ(engine.get("t", "a", 4, std::nullopt)->version, 4U);
  EXPECT_EQ(engine.get("t", "a", 3, std::nullopt).error().code, Code::kNotFound);
  EXPECT_EQ(engine.get("t", "missing", std::nullopt, std::nullopt).error().code, Code::kNotFound);
  EXPECT_EQ(engine.stats("t").live_versions, 8U);

  auto dup = run(engine, test::make_mutation(Kind::kCommit, "a", 2, 3, "2"));
  ASSERT_TRUE(dup);
  EXPECT_EQ(dup->version, 3U);
  auto next = run(engine, test::make_mutation(Kind::kCommit, "a", 11, 50));
  ASSERT_TRUE(next);
  EXPECT_EQ(next->version, 12U);
  EXPECT_EQ(next->wal_seq, 12U);
}

TEST(IT_ENGINE, GetRejectsVersionAndCheckpointTogether) {
  fs::CrashFs fs(1);
  test::make_dir(fs);
  FakeClock clock;
  auto opened = Engine::open(fs, test::manual_options(clock));
  ASSERT_TRUE(opened);
  EXPECT_EQ((*opened)->get("t", "s", 1, std::string("c")).error().code, Code::kInvalidArgument);
}

TEST(IT_ENGINE, ExternalizesLargeItemsAndSnapshotsAcrossRestart) {
  fs::CrashFs fs(11);
  std::array<std::byte, 16> uuid{};
  uuid[0] = std::byte{9};
  ASSERT_TRUE(format_store(fs, "s", uuid).ok());
  FakeClock clock;
  auto options = test::manual_options(clock);
  options.dir = "s";
  const std::string big(options.blob_inline_threshold + 100, 'x');
  {
    auto opened = Engine::open(fs, options);
    ASSERT_TRUE(opened) << opened.error().msg;
    auto& engine = **opened;
    ASSERT_TRUE(run(engine, test::make_mutation(Kind::kCreate, "a", 0, 1)));
    ASSERT_TRUE(run(engine, test::make_mutation(Kind::kCommit, "a", 1, 2, big)));
    ASSERT_TRUE(engine.snapshot_now().ok());
    ASSERT_TRUE(run(engine, test::make_mutation(Kind::kCommit, "a", 2, 3, "tail")));
    auto head = engine.get("t", "a", 2, std::nullopt);
    ASSERT_TRUE(head);
    EXPECT_TRUE(std::holds_alternative<session::BlobRef>(head->state.at("k").front().v));
  }
  fs.crash();
  auto reopened = Engine::open(fs, options);
  ASSERT_TRUE(reopened) << reopened.error().msg;
  auto& engine = **reopened;
  EXPECT_EQ(engine.get("t", "a", std::nullopt, std::nullopt)->version, 3U);
  auto blob = engine.get("t", "a", 2, std::nullopt);
  ASSERT_TRUE(blob);
  EXPECT_EQ(std::get<session::BlobRef>(blob->state.at("k").front().v).length, big.size());
}

}
}