// inv1_test: acknowledged durability across every append, sync, publish and reply cut
#include <gtest/gtest.h>

#include <algorithm>
#include <string>

#include "support/commit_harness.h"

namespace vesta::storage {
namespace {

using test::Oracle;

enum class Cut : uint8_t { kNone, kFsOp, kAfterAppend, kAfterSync, kAfterPublish, kBeforeReply };

struct Counts {
  uint64_t fs_ops = 0;
  uint64_t append = 0;
  uint64_t sync = 0;
  uint64_t publish = 0;
  uint64_t reply = 0;
};

struct Outcome {
  Counts counts;
  test::CheckResult check;
  size_t acked = 0;
  size_t recovered = 0;
  bool crashed = false;
};

Outcome run_once(uint64_t seed, uint64_t segment_max, Cut cut, uint64_t index) {
  fs::CrashFs fs(seed);
  test::make_dir(fs);
  FakeClock clock;
  auto options = test::manual_options(clock, segment_max);
  Outcome outcome;
  const auto hook = [&](Cut kind, uint64_t& counter) {
    return [&, kind] {
      if (cut == kind && counter == index) {
        throw fs::CrashPoint{};
      }
      ++counter;
    };
  };
  options.hooks.after_append = hook(Cut::kAfterAppend, outcome.counts.append);
  options.hooks.after_sync = hook(Cut::kAfterSync, outcome.counts.sync);
  options.hooks.after_publish = hook(Cut::kAfterPublish, outcome.counts.publish);
  options.hooks.before_reply = hook(Cut::kBeforeReply, outcome.counts.reply);
  if (cut == Cut::kFsOp) {
    fs.arm_crash_at(index);
  }
  Oracle oracle;
  try {
    auto engine = Engine::open(fs, options);
    if (engine) {
      for (auto& m : test::random_workload(seed, 50)) {
        oracle.inflight(m.op_id);
        const auto op_id = m.op_id;
        (*engine)->submit(std::move(m), [&oracle, &outcome, op_id](auto result) {
          if (result) {
            oracle.ack(op_id, result->version, result->wal_seq);
            ++outcome.acked;
          }
        });
      }
      while ((*engine)->step_batch()) {
      }
    }
  } catch (const fs::CrashPoint&) {
    outcome.crashed = true;
  }
  outcome.counts.fs_ops = fs.op_count();
  fs.crash(fs::CrashMode::kPrefix);
  const auto recovered = test::recover(fs);
  outcome.recovered = recovered.size();
  outcome.check = oracle.check(recovered);
  return outcome;
}

void sweep_cuts(uint64_t seed, uint64_t segment_max, uint64_t& failures, std::string& first) {
  const auto dry = run_once(seed, segment_max, Cut::kNone, 0);
  EXPECT_TRUE(dry.check) << dry.check.message;
  EXPECT_EQ(dry.acked, 50U);
  const auto probe = [&](Cut cut, uint64_t index) {
    const auto outcome = run_once(seed, segment_max, cut, index);
    if (!outcome.check) {
      ++failures;
      if (first.empty()) {
        first = "seed " + std::to_string(seed) + " segment_max " + std::to_string(segment_max) +
                " cut " + std::to_string(static_cast<int>(cut)) + " index " +
                std::to_string(index) + ": " + outcome.check.message;
      }
    }
  };
  for (uint64_t i = 0; i < dry.counts.fs_ops; ++i) {
    probe(Cut::kFsOp, i);
  }
  for (uint64_t i = 0; i < dry.counts.append; ++i) {
    probe(Cut::kAfterAppend, i);
  }
  for (uint64_t i = 0; i < dry.counts.sync; ++i) {
    probe(Cut::kAfterSync, i);
  }
  for (uint64_t i = 0; i < dry.counts.publish; ++i) {
    probe(Cut::kAfterPublish, i);
  }
  for (uint64_t i = 0; i < dry.counts.reply; ++i) {
    probe(Cut::kBeforeReply, i);
  }
}

TEST(INV_1, GroupCommitOneSyncPerBatch) {
  fs::CrashFs fs(1);
  test::make_dir(fs);
  FakeClock clock;
  auto options = test::manual_options(clock, 64ULL << 20, 10);
  auto engine = Engine::open(fs, options);
  ASSERT_TRUE(engine);
  fs.clear_trace();
  size_t acked = 0;
  for (auto& m : test::random_workload(1, 10)) {
    (*engine)->submit(std::move(m), [&](auto result) { acked += result.has_value(); });
  }
  EXPECT_TRUE((*engine)->step_batch());
  EXPECT_EQ(acked, 10U);
  const auto trace = fs.trace();
  EXPECT_EQ(std::ranges::count_if(trace, [](const auto& l) { return l.starts_with("sync_data"); }),
            1);
  EXPECT_EQ(std::ranges::count_if(trace, [](const auto& l) { return l.starts_with("write"); }),
            10);
}

TEST(INV_1, CrashAtEveryBoundary) {
  uint64_t failures = 0;
  std::string first;
  for (uint64_t seed = 1; seed <= 200; ++seed) {
    sweep_cuts(seed, seed % 2 == 0 ? 64ULL << 20 : 700, failures, first);
  }
  EXPECT_EQ(failures, 0U) << first;
}

#if VESTA_TEST_OMIT_SYNC
TEST(INV_1, NegativeControlLostAck) {
  bool caught = false;
  for (uint64_t seed = 1; seed <= 50 && !caught; ++seed) {
    caught = !run_once(seed, 64ULL << 20, Cut::kNone, 0).check;
  }
  EXPECT_TRUE(caught);
}
#endif

}
}
