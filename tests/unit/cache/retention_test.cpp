// retention_test: lifecycle retention policy, waiting bonus cap, expiry and prefetch timing
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "vesta/cache/cache.h"

namespace vesta::cache {
namespace {

using session::Lifecycle;

Key key_of(const std::string& session, uint64_t version = 1) {
  return Key{"t", session, version, {}};
}

std::vector<std::string> drain(CachePolicy& policy, int64_t now) {
  std::vector<std::string> order;
  while (auto victim = policy.victim("t", now)) {
    order.push_back(victim->session + ":" + std::to_string(victim->version));
    policy.on_erase(*victim);
  }
  return order;
}

TEST(INV_12, RetentionHint) {
  auto policy = make_retention({});
  for (const auto* name : {"complete", "idle", "running", "waiting"}) {
    policy->on_insert(key_of(name), 100, 100.0);
  }
  policy->on_hint("t", "complete", {Lifecycle::kComplete, std::nullopt}, 0);
  policy->on_hint("t", "running", {Lifecycle::kRunning, std::nullopt}, 0);
  policy->on_hint("t", "waiting", {Lifecycle::kWaitingTool, 1000}, 0);
  EXPECT_EQ(drain(*policy, 0),
            (std::vector<std::string>{"complete:1", "idle:1", "running:1", "waiting:1"}));

  auto versions = make_retention({});
  versions->on_insert(key_of("w", 1), 100, 100.0);
  versions->on_insert(key_of("w", 2), 100, 100.0);
  versions->on_hint("t", "w", {Lifecycle::kWaitingTool, 1000}, 0);
  EXPECT_EQ(drain(*versions, 0), (std::vector<std::string>{"w:1", "w:2"}));

  RetentionParams neutral{1.0, 1.0, 1.0, 1.0, 0.5, 300000};
  auto modifiers_off = make_retention(neutral);
  auto reference = make_gdsf();
  const struct {
    const char* session;
    uint64_t charged;
    double cost;
  } shapes[] = {{"a", 100, 50.0}, {"b", 300, 90.0}, {"c", 64, 10.0}, {"d", 500, 400.0}};
  for (const auto& shape : shapes) {
    modifiers_off->on_insert(key_of(shape.session), shape.charged, shape.cost);
    reference->on_insert(key_of(shape.session), shape.charged, shape.cost);
  }
  modifiers_off->on_hint("t", "b", {Lifecycle::kWaitingTool, 1000}, 0);
  modifiers_off->on_hint("t", "c", {Lifecycle::kRunning, std::nullopt}, 0);
  modifiers_off->on_hit(key_of("a"));
  reference->on_hit(key_of("a"));
  EXPECT_EQ(drain(*modifiers_off, 0), drain(*reference, 0));
}

TEST(INV_12, BonusCap) {
  auto policy = make_retention({});
  for (const auto* name : {"a", "b", "c", "d", "e"}) {
    policy->on_insert(key_of(name), 100, 100.0);
  }
  for (const auto* name : {"d", "c", "a", "b"}) {
    policy->on_hint("t", name, {Lifecycle::kWaitingTool, 1000}, 0);
  }
  EXPECT_EQ(drain(*policy, 0),
            (std::vector<std::string>{"a:1", "b:1", "e:1", "c:1", "d:1"}));
}

TEST(INV_12, HintExpiry) {
  auto explicit_resume = make_retention({});
  explicit_resume->on_insert(key_of("running"), 100, 100.0);
  explicit_resume->on_insert(key_of("waiting"), 100, 100.0);
  explicit_resume->on_hint("t", "running", {Lifecycle::kRunning, std::nullopt}, 0);
  explicit_resume->on_hint("t", "waiting", {Lifecycle::kWaitingTool, 500}, 0);
  EXPECT_EQ(explicit_resume->victim("t", 499)->session, "running");
  EXPECT_EQ(explicit_resume->victim("t", 500)->session, "waiting");

  RetentionParams params;
  params.hint_ttl_ms = 1000;
  auto default_ttl = make_retention(params);
  default_ttl->on_insert(key_of("running"), 100, 100.0);
  default_ttl->on_insert(key_of("waiting"), 100, 100.0);
  default_ttl->on_hint("t", "running", {Lifecycle::kRunning, std::nullopt}, 0);
  default_ttl->on_hint("t", "waiting", {Lifecycle::kWaitingTool, std::nullopt}, 200);
  EXPECT_EQ(default_ttl->victim("t", 1199)->session, "running");
  EXPECT_EQ(default_ttl->victim("t", 1200)->session, "waiting");
}

constexpr uint64_t kBytes = 100;
constexpr CostModel kCost{10.0, 10.0};

struct Fixture {
  explicit Fixture(uint64_t quota = 1 << 20)
      : cache({quota * 2, {{"t", quota}}, 0},
              [] { return make_prefetch({}); },
              [this](const Key& key) -> Result<std::string> {
                loads.fetch_add(1);
                if (key.session == "a") a_loads.fetch_add(1);
                return std::string(kBytes, 'p');
              },
              kCost, clock),
        prefetcher(cache, clock) {}

  bool wait_for(const std::atomic<int>& counter, int expected) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (counter.load() < expected && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    return counter.load() >= expected;
  }

  static void settle() {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
    while (std::chrono::steady_clock::now() < until) std::this_thread::yield();
  }

  FakeClock clock;
  std::atomic<int> loads{0};
  std::atomic<int> a_loads{0};
  Cache cache;
  Prefetcher prefetcher;
};

TEST(INV_12, PrefetchTrigger) {
  Fixture fixture;
  const auto resume = fixture.clock.now_ms() + 1000;
  const auto at = resume - static_cast<int64_t>(2 * kCost.cost(kBytes));
  EXPECT_EQ(at, resume - 40);
  fixture.prefetcher.schedule(key_of("a"), at);
  fixture.clock.advance_ms(at - 1 - fixture.clock.now_ms());
  Fixture::settle();
  EXPECT_EQ(fixture.loads.load(), 0);
  fixture.clock.advance_ms(1);
  ASSERT_TRUE(fixture.wait_for(fixture.loads, 1));
  Fixture::settle();
  EXPECT_EQ(fixture.loads.load(), 1);
  EXPECT_EQ(fixture.cache.stats("t").misses, 0);
}

TEST(INV_12, PrefetchCancel) {
  Fixture fixture;
  const auto at = fixture.clock.now_ms() + 100;
  fixture.prefetcher.schedule(key_of("a"), at);
  fixture.prefetcher.schedule(key_of("b"), at);
  fixture.prefetcher.cancel("t", "a");
  fixture.clock.advance_ms(200);
  ASSERT_TRUE(fixture.wait_for(fixture.loads, 1));
  Fixture::settle();
  EXPECT_EQ(fixture.loads.load(), 1);
  EXPECT_EQ(fixture.a_loads.load(), 0);

  fixture.prefetcher.schedule(key_of("a", 1), fixture.clock.now_ms() + 100);
  fixture.prefetcher.schedule(key_of("a", 2), fixture.clock.now_ms() + 100);
  fixture.clock.advance_ms(100);
  ASSERT_TRUE(fixture.wait_for(fixture.a_loads, 1));
  Fixture::settle();
  EXPECT_EQ(fixture.a_loads.load(), 1);

  fixture.prefetcher.schedule(key_of("a", 3), fixture.clock.now_ms() + 100);
  fixture.prefetcher.stop();
  fixture.clock.advance_ms(200);
  Fixture::settle();
  EXPECT_EQ(fixture.a_loads.load(), 1);
  fixture.prefetcher.stop();
}

TEST(INV_12, ZeroForegroundReadOnHit) {
  Fixture fixture;
  fixture.prefetcher.schedule(key_of("a"), fixture.clock.now_ms());
  ASSERT_TRUE(fixture.wait_for(fixture.loads, 1));
  Fixture::settle();
  const auto foreground = fixture.cache.get(key_of("a"));
  ASSERT_TRUE(foreground);
  EXPECT_EQ((*foreground)->size(), kBytes);
  EXPECT_EQ(fixture.loads.load(), 1);
  const auto stats = fixture.cache.stats("t");
  EXPECT_EQ(stats.hits, 1);
  EXPECT_EQ(stats.misses, 0);
  EXPECT_EQ(stats.wasted_prefetch, 0);

  Fixture small(600);
  small.prefetcher.schedule(key_of("k0"), small.clock.now_ms());
  ASSERT_TRUE(small.wait_for(small.loads, 1));
  Fixture::settle();
  for (const auto* name : {"k1", "k2", "k3", "k4"}) {
    ASSERT_TRUE(small.cache.get(key_of(name)));
  }
  const auto wasted = small.cache.stats("t");
  EXPECT_GE(wasted.evictions, 1);
  EXPECT_EQ(wasted.wasted_prefetch, kBytes);
}

}
}
