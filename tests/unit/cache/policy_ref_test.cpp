// policy_ref_test: compare eviction policies with linear-scan models
#include "vesta/cache/cache.h"

#include <algorithm>
#include <array>
#include <random>

#include <gtest/gtest.h>

namespace {

using vesta::cache::Key;

struct Entry {
  uint64_t charged;
  double cost;
  unsigned frequency;
  double score;
  int last_use;
};

void compare_order(bool gdsf) {
  auto policy = gdsf ? vesta::cache::make_gdsf() : vesta::cache::make_lru();
  const vesta::cache::CostModel cost_model{12.0, 128.0};
  const std::array<std::string, 2> tenants{"alpha", "beta"};
  std::array<std::map<Key, Entry>, 2> entries;
  std::array<double, 2> clocks{};
  std::array<uint64_t, 2> occupied{};
  std::mt19937 rng(201);
  constexpr uint64_t quota = 4096;
  for (int op = 0; op < 10000; ++op) {
    SCOPED_TRACE(op);
    const auto tenant = rng() % tenants.size();
    const auto id = rng() % 64;
    const Key key{tenants[tenant], "session", id, {}};
    auto& items = entries[tenant];
    auto existing = items.find(key);
    if (existing != items.end()) {
      policy->on_hit(key);
      auto& entry = existing->second;
      entry.last_use = op;
      if (entry.frequency < 256) ++entry.frequency;
      entry.score = clocks[tenant] + entry.frequency * entry.cost / entry.charged;
    } else {
      const uint64_t charged = 64 + 64 * (rng() % 8);
      const double cost = cost_model.cost(charged - 32);
      while (occupied[tenant] + charged > quota) {
        const auto oldest = std::min_element(items.begin(), items.end(),
            [gdsf](const auto& left, const auto& right) {
              return gdsf ? left.second.score < right.second.score
                          : left.second.last_use < right.second.last_use;
            });
        ASSERT_NE(oldest, items.end());
        ASSERT_EQ(policy->victim(tenants[tenant], op), oldest->first);
        policy->on_erase(oldest->first);
        clocks[tenant] = std::max(clocks[tenant], oldest->second.score);
        occupied[tenant] -= oldest->second.charged;
        items.erase(oldest);
      }
      items.emplace(key, Entry{charged, cost, 1, clocks[tenant] + cost / charged, op});
      policy->on_insert(key, charged, cost);
      occupied[tenant] += charged;
    }
  }
}

TEST(INV_12, LruOrder) { compare_order(false); }

TEST(INV_12, GdsfReferenceOrder) {
  compare_order(true);

  auto policy = vesta::cache::make_gdsf();
  const Key first{"tenant", "first", 0, {}};
  const Key second{"tenant", "second", 0, {}};
  policy->on_insert(second, 1, 256);
  policy->on_insert(first, 1, 1);
  for (int hit = 0; hit < 300; ++hit) policy->on_hit(first);
  ASSERT_EQ(policy->victim("tenant", 0), first);
  policy->on_erase(first);
  policy->on_insert(first, 1, 1);
  ASSERT_EQ(policy->victim("tenant", 0), second);
  policy->on_erase(second);
  policy->on_erase(first);
  EXPECT_EQ(policy->victim("tenant", 0), std::nullopt);
}

}
