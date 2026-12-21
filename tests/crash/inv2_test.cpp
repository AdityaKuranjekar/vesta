// inv2_test: CAS single winner and no visibility of staged versions before sync
#include <gtest/gtest.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "support/commit_harness.h"

namespace vesta::storage {
namespace {

using Kind = session::Mutation::Kind;
using Reply = Result<session::MutationResult>;

TEST(INV_2, NoPreSyncVisibility) {
  fs::CrashFs fs(3);
  test::make_dir(fs);
  FakeClock clock;
  auto options = test::manual_options(clock);
  std::atomic<Engine*> self{nullptr};
  std::vector<size_t> seen_sessions;
  std::vector<bool> seen_get;
  const auto probe = [&] {
    auto* engine = self.load();
    seen_sessions.push_back(engine->root()->sessions->size());
    seen_get.push_back(engine->get("t", "s", std::nullopt, std::nullopt).has_value());
  };
  options.hooks.after_append = probe;
  options.hooks.after_sync = probe;
  auto opened = Engine::open(fs, options);
  ASSERT_TRUE(opened);
  auto engine = std::move(*opened);
  self.store(engine.get());

  std::optional<Reply> reply;
  engine->submit(test::make_mutation(Kind::kCreate, "s", 0, 1), [&](Reply r) { reply = r; });
  ASSERT_TRUE(engine->step_batch());
  ASSERT_TRUE(reply && *reply);
  ASSERT_EQ(seen_sessions.size(), 2U);
  EXPECT_EQ(seen_sessions[0], 0U);
  EXPECT_EQ(seen_sessions[1], 0U);
  EXPECT_FALSE(seen_get[0]);
  EXPECT_FALSE(seen_get[1]);
  EXPECT_TRUE(engine->get("t", "s", std::nullopt, std::nullopt).has_value());
}

TEST(INV_2, CasSingleWinner) {
  fs::CrashFs fs(4);
  test::make_dir(fs);
  storage::Options options;
  options.dir = "w";
  options.batch_max_us = 200;
  auto opened = Engine::open(fs, options);
  ASSERT_TRUE(opened);
  auto engine = std::move(*opened);

  std::mutex mu;
  std::vector<Reply> replies;
  {
    std::atomic<bool> created{false};
    engine->submit(test::make_mutation(Kind::kCreate, "s", 0, 1), [&](Reply r) {
      EXPECT_TRUE(r);
      created.store(true);
    });
    while (!created.load()) {
      std::this_thread::yield();
    }
  }

  constexpr int kThreads = 16;
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; ++i) {
    threads.emplace_back([&, i] {
      engine->submit(test::make_mutation(Kind::kCommit, "s", 1, 100 + i, std::to_string(i)),
                     [&](Reply r) {
                       std::lock_guard lock(mu);
                       replies.push_back(std::move(r));
                       done.fetch_add(1);
                     });
    });
  }
  for (auto& thread : threads) {
    thread.join();
  }
  while (done.load() < kThreads) {
    std::this_thread::yield();
  }

  int wins = 0;
  for (const auto& reply : replies) {
    if (reply) {
      ++wins;
      EXPECT_EQ(reply->version, 2U);
    } else {
      EXPECT_EQ(reply.error().code, Code::kVersionConflict);
      EXPECT_EQ(reply.error().current_version, 2U);
    }
  }
  EXPECT_EQ(wins, 1);
  auto head = engine->get("t", "s", std::nullopt, std::nullopt);
  ASSERT_TRUE(head);
  EXPECT_EQ(head->version, 2U);
}

}
}