// index_test: copy-on-write staging, K-pruning and root publication
#include <gtest/gtest.h>

#include <memory>

#include "storage/index.h"

namespace vesta::storage {
namespace {

session::SessionState make_state(uint64_t first, uint64_t last) {
  session::SessionState state;
  for (uint64_t v = first; v <= last; ++v) {
    auto version = std::make_shared<session::Version>();
    version->version = v;
    state.versions.push_back(std::move(version));
  }
  return state;
}

const Key kKey{"t", "s"};

TEST(StorageIndex, StagedStateInvisibleUntilPublished) {
  Index index(4, std::make_shared<RetryTable>());
  index.stage(kKey, make_state(1, 1), false);
  EXPECT_TRUE(index.dirty());
  EXPECT_TRUE(index.touched(kKey));
  EXPECT_NE(index.find(kKey), nullptr);
  EXPECT_TRUE(index.root()->sessions->empty());
  const auto published = index.publish(std::make_shared<RetryTable>(), 7);
  EXPECT_EQ(published->last_seq, 7U);
  EXPECT_EQ(index.root()->sessions->size(), 1U);
  EXPECT_FALSE(index.dirty());
  EXPECT_FALSE(index.touched(kKey));
}

TEST(StorageIndex, PinnedRootUnchangedByLaterPublish) {
  Index index(4, std::make_shared<RetryTable>());
  index.stage(kKey, make_state(1, 1), false);
  index.publish(nullptr, 1);
  const auto pinned = index.root();
  index.stage(kKey, make_state(1, 2), false);
  index.publish(nullptr, 2);
  EXPECT_EQ(pinned->sessions->at(kKey)->versions.size(), 1U);
  EXPECT_EQ(index.root()->sessions->at(kKey)->versions.size(), 2U);
}

TEST(StorageIndex, PrunesToLastKOnStage) {
  Index index(3, std::make_shared<RetryTable>());
  index.stage(kKey, make_state(1, 6), false);
  const auto state = index.find(kKey);
  ASSERT_NE(state, nullptr);
  ASSERT_EQ(state->versions.size(), 3U);
  EXPECT_EQ(state->versions.front()->version, 4U);
  EXPECT_EQ(state->versions.back()->version, 6U);
}

TEST(StorageIndex, KeepsCheckpointedVersionsBeyondK) {
  Index index(2, std::make_shared<RetryTable>());
  auto state = make_state(1, 6);
  state.checkpoints["base"] = 1;
  index.stage(kKey, std::move(state), false);
  const auto staged = index.find(kKey);
  ASSERT_NE(staged, nullptr);
  EXPECT_EQ(staged->versions.front()->version, 1U);
  EXPECT_EQ(staged->versions.back()->version, 6U);
  EXPECT_EQ(staged->versions.size(), 3U);
}

TEST(StorageIndex, DeleteSkipsPruning) {
  Index index(1, std::make_shared<RetryTable>());
  index.stage(kKey, session::SessionState{}, true);
  const auto state = index.find(kKey);
  ASSERT_NE(state, nullptr);
  EXPECT_TRUE(state->versions.empty());
}

TEST(StorageIndex, DiscardDropsStagedWork) {
  Index index(4, std::make_shared<RetryTable>());
  index.stage(kKey, make_state(1, 1), false);
  index.discard();
  EXPECT_FALSE(index.dirty());
  EXPECT_EQ(index.find(kKey), nullptr);
  EXPECT_TRUE(index.root()->sessions->empty());
}

TEST(StorageIndex, UntouchedSessionsShareStateAcrossPublishes) {
  Index index(4, std::make_shared<RetryTable>());
  const Key other{"t", "o"};
  index.stage(kKey, make_state(1, 1), false);
  index.stage(other, make_state(1, 1), false);
  index.publish(nullptr, 2);
  const auto before = index.root()->sessions->at(other);
  index.stage(kKey, make_state(1, 2), false);
  index.publish(nullptr, 3);
  EXPECT_EQ(index.root()->sessions->at(other), before);
}

}
}
