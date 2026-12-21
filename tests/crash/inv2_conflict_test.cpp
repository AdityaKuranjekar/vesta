// inv2_conflict_test: replies that depend on a staged predecessor wait for its publication
#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "support/commit_harness.h"

namespace vesta::storage {
namespace {

using Kind = session::Mutation::Kind;

struct Rig {
  Rig() : fs(2) {
    test::make_dir(fs);
    options = test::manual_options(clock, 64ULL << 20, 8);
    options.hooks.after_publish = [this] { events.push_back("publish"); };
  }

  void open() {
    auto opened = Engine::open(fs, options);
    ASSERT_TRUE(opened);
    engine = std::move(*opened);
  }

  void submit(const std::string& tag, session::Mutation m) {
    engine->submit(std::move(m), [this, tag](auto result) {
      events.push_back(tag);
      results[tag] = std::move(result);
    });
  }

  void settle() {
    while (engine->step_batch()) {
    }
  }

  size_t index_of(const std::string& tag) const {
    return static_cast<size_t>(std::ranges::find(events, tag) - events.begin());
  }

  fs::CrashFs fs;
  FakeClock clock;
  storage::Options options;
  std::unique_ptr<Engine> engine;
  std::vector<std::string> events;
  std::map<std::string, Result<session::MutationResult>> results;
};

void expect_failed_batch_unknown() {
  Rig rig;
  rig.open();
  rig.submit("create", test::make_mutation(Kind::kCreate, "s", 0, 1));
  rig.settle();
  rig.fs.inject(fs::FaultKind::kSyncEio, rig.fs.op_count() + 1);
  rig.submit("win", test::make_mutation(Kind::kCommit, "s", 1, 2));
  rig.submit("lose", test::make_mutation(Kind::kCommit, "s", 1, 3));
  rig.settle();
  ASSERT_FALSE(rig.results.at("win"));
  ASSERT_FALSE(rig.results.at("lose"));
  EXPECT_EQ(rig.results.at("win").error().code, Code::kOutcomeUnknown);
  EXPECT_EQ(rig.results.at("lose").error().code, Code::kOutcomeUnknown);
}

TEST(INV_2, ConflictNeverNamesUnpublished) {
  expect_failed_batch_unknown();
  Rig rig;
  rig.open();
  rig.submit("create", test::make_mutation(Kind::kCreate, "s", 0, 1));
  rig.settle();
  rig.events.clear();

  rig.submit("win", test::make_mutation(Kind::kCommit, "s", 1, 2));
  rig.submit("lose", test::make_mutation(Kind::kCommit, "s", 1, 3));
  rig.submit("dup", test::make_mutation(Kind::kCreate, "s", 0, 4));
  rig.submit("again", test::make_mutation(Kind::kCreate, "n", 0, 5));
  rig.submit("exists", test::make_mutation(Kind::kCreate, "n", 0, 6));
  rig.submit("del", test::make_mutation(Kind::kDelete, "s", 2, 7));
  rig.submit("gone", test::make_mutation(Kind::kCommit, "s", 3, 8));
  rig.settle();

  ASSERT_TRUE(rig.results.at("win"));
  ASSERT_FALSE(rig.results.at("lose"));
  EXPECT_EQ(rig.results.at("lose").error().code, Code::kVersionConflict);
  EXPECT_EQ(rig.results.at("lose").error().current_version, 2U);
  EXPECT_EQ(rig.results.at("exists").error().code, Code::kAlreadyExists);
  EXPECT_EQ(rig.results.at("gone").error().code, Code::kNotFound);
  const size_t published = rig.index_of("publish");
  ASSERT_LT(published, rig.events.size());
  for (const auto* tag : {"win", "lose", "dup", "again", "exists", "del", "gone"}) {
    EXPECT_GT(rig.index_of(tag), published) << tag;
  }
}

}
}