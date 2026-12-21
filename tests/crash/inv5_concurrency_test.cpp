// inv5_concurrency_test: concurrent duplicates of one operation commit exactly once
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

TEST(INV_5, EngineConcurrentDuplicates) {
  fs::CrashFs fs(6);
  test::make_dir(fs);
  storage::Options options;
  options.dir = "w";
  options.batch_max_us = 200;
  auto opened = Engine::open(fs, options);
  ASSERT_TRUE(opened);
  auto engine = std::move(*opened);

  constexpr int kThreads = 16;
  std::mutex mu;
  std::vector<Reply> replies;
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; ++i) {
    threads.emplace_back([&] {
      engine->submit(test::make_mutation(Kind::kCreate, "s", 0, 77), [&](Reply r) {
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
  for (const auto& reply : replies) {
    ASSERT_TRUE(reply);
    EXPECT_EQ(reply->version, 1U);
    EXPECT_EQ(reply->wal_seq, 1U);
  }
  EXPECT_EQ(engine->root()->last_seq, 1U);
}

}
}