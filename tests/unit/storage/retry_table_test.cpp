// retry_table_test: INV-5 idempotency, reuse, pending-join, and expiry tests
#include "vesta/storage/retry_table.h"

#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace vesta::storage {
namespace {

OpId make_op_id(uint8_t seed) {
  OpId id{};
  for (size_t i = 0; i < id.size(); ++i) {
    id[i] = static_cast<std::byte>(seed + i);
  }
  return id;
}

Fingerprint make_fp(uint8_t seed) {
  Fingerprint fp{};
  for (size_t i = 0; i < fp.size(); ++i) {
    fp[i] = static_cast<std::byte>(seed * 3 + i);
  }
  return fp;
}

TEST(INV_5, SameBytesSameResult) {
  RetryTable table;
  EXPECT_EQ(table.size(), 0U);

  const OpId op1 = make_op_id(1);
  const Fingerprint fp1 = make_fp(10);
  const auto miss = table.lookup("tenant-a", op1, fp1);
  EXPECT_EQ(miss.first, Hit::kMiss);
  EXPECT_FALSE(miss.second.has_value());

  const session::MutationResult res1{7, 42};
  table.insert("tenant-a", op1, fp1, res1, 42);
  EXPECT_EQ(table.size(), 1U);

  const auto hit1 = table.lookup("tenant-a", op1, fp1);
  ASSERT_EQ(hit1.first, Hit::kSame);
  ASSERT_TRUE(hit1.second.has_value());
  EXPECT_EQ(hit1.second->version, 7U);
  EXPECT_EQ(hit1.second->wal_seq, 42U);

  const auto other_tenant = table.lookup("tenant-b", op1, fp1);
  EXPECT_EQ(other_tenant.first, Hit::kMiss);
  EXPECT_FALSE(other_tenant.second.has_value());

  const Fingerprint fp2 = make_fp(20);
  const session::MutationResult res2{1, 43};
  table.insert("tenant-b", op1, fp2, res2, 43);
  EXPECT_EQ(table.size(), 2U);

  const auto hit2 = table.lookup("tenant-b", op1, fp2);
  ASSERT_EQ(hit2.first, Hit::kSame);
  ASSERT_TRUE(hit2.second.has_value());
  EXPECT_EQ(hit2.second->version, 1U);
  EXPECT_EQ(hit2.second->wal_seq, 43U);

  RetryTable copy(table);
  EXPECT_EQ(copy.size(), 2U);
  const OpId op2 = make_op_id(2);
  copy.insert("tenant-a", op2, fp1, session::MutationResult{8, 44}, 44);
  EXPECT_EQ(copy.size(), 3U);
  EXPECT_EQ(table.size(), 2U);
  EXPECT_EQ(table.lookup("tenant-a", op2, fp1).first, Hit::kMiss);

  RetryTable assigned;
  assigned = copy;
  EXPECT_EQ(assigned.size(), 3U);
  const auto assigned_hit = assigned.lookup("tenant-a", op2, fp1);
  ASSERT_EQ(assigned_hit.first, Hit::kSame);
  ASSERT_TRUE(assigned_hit.second.has_value());
  EXPECT_EQ(assigned_hit.second->version, 8U);
  EXPECT_EQ(assigned_hit.second->wal_seq, 44U);
}

TEST(INV_5, Reuse) {
  RetryTable table;
  const OpId op1 = make_op_id(5);
  const Fingerprint fp1 = make_fp(1);
  Fingerprint fp_one_bit = fp1;
  fp_one_bit[31] ^= std::byte{1};

  table.insert("tenant-a", op1, fp1, session::MutationResult{3, 100}, 100);

  const auto reused = table.lookup("tenant-a", op1, fp_one_bit);
  EXPECT_EQ(reused.first, Hit::kReused);
  EXPECT_FALSE(reused.second.has_value());

  const auto still_same = table.lookup("tenant-a", op1, fp1);
  ASSERT_EQ(still_same.first, Hit::kSame);
  ASSERT_TRUE(still_same.second.has_value());
  EXPECT_EQ(still_same.second->version, 3U);
  EXPECT_EQ(still_same.second->wal_seq, 100U);

  const auto cross_tenant = table.lookup("tenant-b", op1, fp_one_bit);
  EXPECT_EQ(cross_tenant.first, Hit::kMiss);
  EXPECT_FALSE(cross_tenant.second.has_value());
}

TEST(INV_5, ConcurrentDuplicates) {
  {
    RetryTable table;
    const OpId op1 = make_op_id(11);
    const Fingerprint fp1 = make_fp(11);
    const session::MutationResult expected{4, 77};

    std::vector<session::MutationResult> observed;
    for (int i = 0; i < 4; ++i) {
      table.join_pending(op1, [&](Result<session::MutationResult> r) {
        ASSERT_TRUE(r.has_value());
        observed.push_back(*r);
        const auto check = table.lookup("tenant-a", op1, fp1);
        EXPECT_EQ(check.first, Hit::kSame);
      });
    }
    EXPECT_TRUE(observed.empty());

    table.insert("tenant-a", op1, fp1, expected, 77);
    ASSERT_EQ(observed.size(), 4U);
    for (const auto& r : observed) {
      EXPECT_EQ(r.version, expected.version);
      EXPECT_EQ(r.wal_seq, expected.wal_seq);
    }

    bool post_called = false;
    table.join_pending(op1, [&](Result<session::MutationResult> r) {
      post_called = true;
      ASSERT_TRUE(r.has_value());
      EXPECT_EQ(r->version, expected.version);
      EXPECT_EQ(r->wal_seq, expected.wal_seq);
    });
    EXPECT_TRUE(post_called);
  }

  constexpr int kThreads = 16;
  constexpr int kRounds = 32;
  RetryTable table;

  for (int round = 0; round < kRounds; ++round) {
    const OpId op = make_op_id(static_cast<uint8_t>(20 + round));
    const Fingerprint fp = make_fp(static_cast<uint8_t>(20 + round));
    const uint64_t seq = static_cast<uint64_t>(round + 1);
    const session::MutationResult expected{seq, seq};

    std::atomic<int> executions{0};
    std::atomic<int> completions{0};
    std::mutex results_mu;
    std::vector<session::MutationResult> results;
    std::barrier start_gate(kThreads);

    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&, t]() {
        start_gate.arrive_and_wait();
        if (t == 0) {
          executions.fetch_add(1, std::memory_order_relaxed);
          table.insert("tenant-a", op, fp, expected, seq);
        } else {
          table.join_pending(op, [&](Result<session::MutationResult> r) {
            ASSERT_TRUE(r.has_value());
            {
              std::lock_guard lock(results_mu);
              results.push_back(*r);
            }
            completions.fetch_add(1, std::memory_order_release);
          });
          const auto looked_up = table.lookup("tenant-a", op, fp);
          if (looked_up.first == Hit::kSame) {
            ASSERT_TRUE(looked_up.second.has_value());
            EXPECT_EQ(looked_up.second->wal_seq, seq);
          }
        }
      });
    }
    for (auto& th : threads) {
      th.join();
    }

    EXPECT_EQ(executions.load(), 1);
    EXPECT_EQ(completions.load(), kThreads - 1);
    ASSERT_EQ(results.size(), static_cast<size_t>(kThreads - 1));
    for (const auto& r : results) {
      EXPECT_EQ(r.version, expected.version);
      EXPECT_EQ(r.wal_seq, expected.wal_seq);
    }
  }
}

TEST(INV_5, ExpiryWindow) {
  constexpr uint64_t kHorizon = 5;
  RetryTable table;

  const OpId op1 = make_op_id(1);
  const OpId op2 = make_op_id(2);
  const OpId op3 = make_op_id(3);
  const Fingerprint fp1 = make_fp(1);
  const Fingerprint fp2 = make_fp(2);
  const Fingerprint fp3 = make_fp(3);
  const Fingerprint fp_other = make_fp(99);

  table.insert("tenant-a", op1, fp1, session::MutationResult{1, 1}, 1);
  table.insert("tenant-a", op2, fp2, session::MutationResult{2, 2}, 2);
  table.insert("tenant-a", op3, fp3, session::MutationResult{3, 3}, 3);
  EXPECT_EQ(table.size(), 3U);

  auto advance_to = [&](uint64_t current_seq) {
    if (current_seq >= kHorizon) {
      table.expire_through(current_seq - kHorizon);
    }
  };

  advance_to(5);
  EXPECT_EQ(table.size(), 3U);
  EXPECT_EQ(table.lookup("tenant-a", op1, fp1).first, Hit::kSame);
  EXPECT_EQ(table.lookup("tenant-a", op1, fp_other).first, Hit::kReused);

  advance_to(6);
  EXPECT_EQ(table.size(), 2U);
  EXPECT_EQ(table.lookup("tenant-a", op1, fp1).first, Hit::kMiss);
  EXPECT_EQ(table.lookup("tenant-a", op1, fp_other).first, Hit::kMiss);
  EXPECT_EQ(table.lookup("tenant-a", op2, fp2).first, Hit::kSame);
  EXPECT_EQ(table.lookup("tenant-a", op3, fp3).first, Hit::kSame);

  advance_to(7);
  EXPECT_EQ(table.size(), 1U);
  EXPECT_EQ(table.lookup("tenant-a", op2, fp2).first, Hit::kMiss);
  EXPECT_EQ(table.lookup("tenant-a", op3, fp3).first, Hit::kSame);

  advance_to(8);
  EXPECT_EQ(table.size(), 0U);
  EXPECT_EQ(table.lookup("tenant-a", op3, fp3).first, Hit::kMiss);

  bool re_inserted_cb = false;
  table.join_pending(op1, [&](Result<session::MutationResult> r) {
    re_inserted_cb = true;
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->version, 9U);
    EXPECT_EQ(r->wal_seq, 9U);
  });
  EXPECT_FALSE(re_inserted_cb);
  table.insert("tenant-a", op1, fp_other, session::MutationResult{9, 9}, 9);
  EXPECT_TRUE(re_inserted_cb);
  const auto after_reinsert = table.lookup("tenant-a", op1, fp_other);
  ASSERT_EQ(after_reinsert.first, Hit::kSame);
  ASSERT_TRUE(after_reinsert.second.has_value());
  EXPECT_EQ(after_reinsert.second->wal_seq, 9U);

  RetryTable horizon_one;
  const OpId op_single = make_op_id(50);
  horizon_one.insert("tenant-a", op_single, fp1, session::MutationResult{1, 10}, 10);
  horizon_one.expire_through(9);
  EXPECT_EQ(horizon_one.lookup("tenant-a", op_single, fp1).first, Hit::kSame);
  horizon_one.expire_through(10);
  EXPECT_EQ(horizon_one.lookup("tenant-a", op_single, fp1).first, Hit::kMiss);
  EXPECT_EQ(horizon_one.size(), 0U);
}

}  // namespace
}  // namespace vesta::storage
