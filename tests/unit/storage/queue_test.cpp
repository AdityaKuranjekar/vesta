// queue_test: deterministic admission and batch collection
#include <gtest/gtest.h>

#include <atomic>
#include <thread>
#include <vector>

#include "vesta/fs/crash_fs.h"
#include "vesta/storage/engine.h"

namespace vesta::storage {
namespace {

TEST(StorageQueue, ManualStepsRespectBatchCountAndFifo) {
  fs::CrashFs fs(1);
  FakeClock clock;
  Options options;
  options.clock = &clock;
  options.manual_writer = true;
  options.batch_max_records = 2;
  options.queue_max_items = 3;
  std::vector<int> completed;
  auto engine = Engine::open(fs, options);
  ASSERT_TRUE(engine);
  for (int id = 0; id < 3; ++id) {
    (*engine)->submit({}, [&, id](auto result) {
      EXPECT_FALSE(result.has_value());
      completed.push_back(id);
    });
  }
  (*engine)->submit({}, [](auto result) {
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Code::kBusy);
  });
  EXPECT_TRUE(completed.empty());
  EXPECT_TRUE((*engine)->step_batch());
  EXPECT_EQ(completed, (std::vector<int>{0, 1}));
  EXPECT_TRUE((*engine)->step_batch());
  EXPECT_EQ(completed, (std::vector<int>{0, 1, 2}));
  EXPECT_FALSE((*engine)->step_batch());
}

TEST(StorageQueue, BoundsConcurrentAdmissionAndReleasesCapacity) {
  fs::CrashFs fs(1);
  FakeClock clock;
  Options options;
  options.clock = &clock;
  options.manual_writer = true;
  options.queue_max_items = 4;
  std::atomic<int> busy = 0;
  std::atomic<int> drained = 0;
  auto engine = Engine::open(fs, options);
  ASSERT_TRUE(engine);
  const auto submit = [&] {
    (*engine)->submit({}, [&](auto result) {
      ASSERT_FALSE(result);
      if (result.error().code == Code::kBusy) {
        ++busy;
      } else {
        ++drained;
      }
    });
  };
  std::vector<std::thread> producers;
  for (int i = 0; i < 12; ++i) {
    producers.emplace_back(submit);
  }
  for (auto& producer : producers) {
    producer.join();
  }
  EXPECT_EQ(busy.load(), 8);
  EXPECT_EQ(drained.load(), 0);
  EXPECT_TRUE((*engine)->step_batch());
  EXPECT_EQ(drained.load(), 4);
  submit();
  EXPECT_TRUE((*engine)->step_batch());
  EXPECT_EQ(drained.load(), 5);
}

TEST(StorageQueue, ByteLimitRejectsOversizedPayloadAndAccountsForQueuedItems) {
  fs::CrashFs fs(1);
  FakeClock clock;
  Options options;
  options.clock = &clock;
  options.manual_writer = true;
  options.queue_max_bytes = 4096;
  int completed = 0;
  auto engine = Engine::open(fs, options);
  ASSERT_TRUE(engine);

  const auto submit_payload = [&](size_t size, Completion callback) {
    session::Mutation mutation;
    mutation.patches.push_back({session::Patch::Kind::kSet, "key",
                                session::Item{std::string(size, 'x')}});
    (*engine)->submit(std::move(mutation), std::move(callback));
  };
  const auto expect_busy = [](auto result) {
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Code::kBusy);
  };
  submit_payload(4096, expect_busy);
  const auto complete = [&](auto) { ++completed; };
  submit_payload(2048, complete);
  submit_payload(2048, expect_busy);
  EXPECT_EQ(completed, 0);
  EXPECT_TRUE((*engine)->step_batch());
  submit_payload(2048, complete);
  EXPECT_TRUE((*engine)->step_batch());
  EXPECT_EQ(completed, 2);
}

TEST(StorageQueue, ManualStepUsesInjectedBatchDeadline) {
  class AdvancingClock final : public Clock {
   public:
    int64_t now_ms() override { return 0; }
    int64_t steady_us() override { return tick_++; }

   private:
    int64_t tick_ = 0;
  };

  fs::CrashFs fs(1);
  AdvancingClock clock;
  Options options;
  options.clock = &clock;
  options.manual_writer = true;
  options.batch_max_us = 1;
  int completed = 0;
  auto engine = Engine::open(fs, options);
  ASSERT_TRUE(engine);
  (*engine)->submit({}, [&](auto) { ++completed; });
  (*engine)->submit({}, [&](auto) { ++completed; });
  EXPECT_TRUE((*engine)->step_batch());
  EXPECT_EQ(completed, 1);
  EXPECT_TRUE((*engine)->step_batch());
  EXPECT_EQ(completed, 2);
}

TEST(StorageQueue, ShutdownDrainsBackgroundWriterAndClosesAdmission) {
  fs::CrashFs fs(1);
  Options options;
  options.batch_max_us = 1'000'000;
  std::atomic<int> completed = 0;
  auto engine = Engine::open(fs, options);
  ASSERT_TRUE(engine);
  EXPECT_FALSE((*engine)->step_batch());
  (*engine)->submit({}, [&](auto) { ++completed; });
  (*engine)->shutdown();
  EXPECT_EQ(completed.load(), 1);
  EXPECT_FALSE((*engine)->write_path_open());
  (*engine)->submit({}, [](auto result) {
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, Code::kUnavailable);
  });
}

}
}