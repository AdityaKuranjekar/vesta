// arc_test: reference and byte-weighted ARC eviction traces
#include <gtest/gtest.h>

#include <map>

#include "vesta/cache/cache.h"

namespace vesta::cache {
namespace {

class Trace {
 public:
  explicit Trace(uint64_t capacity) : capacity_(capacity), policy_(make_arc(capacity)) {}

  std::string access(char page, uint64_t charge = 1) {
    const Key key{"tenant", std::string(1, page)};
    if (residents_.contains(key)) {
      policy_->on_hit(key);
      return {};
    }

    policy_->on_insert(key, charge, 0.0);
    std::string evicted;
    while (charge > capacity_ - occupied_) {
      const auto victim = policy_->victim(key.tenant, 0);
      if (!victim || !residents_.contains(*victim)) {
        ADD_FAILURE() << "No resident victim during admission of " << page;
        return evicted;
      }
      evicted += victim->session;
      occupied_ -= residents_.at(*victim);
      residents_.erase(*victim);
      policy_->on_erase(*victim);
    }
    residents_.emplace(key, charge);
    occupied_ += charge;
    return evicted;
  }

 private:
  const uint64_t capacity_;
  std::unique_ptr<CachePolicy> policy_;
  std::map<Key, uint64_t> residents_;
  uint64_t occupied_ = 0;
};

TEST(INV_12, ArcReference) {
  Trace cyclic(3);
  for (const char page : std::string("123123123")) {
    EXPECT_EQ(cyclic.access(page), "");
  }

  Trace scan(3);
  for (const char page : std::string("AABB0")) {
    EXPECT_EQ(scan.access(page), "");
  }
  for (const char page : std::string("123456789")) {
    EXPECT_EQ(scan.access(page), std::string(1, static_cast<char>(page - 1)));
  }
  EXPECT_EQ(scan.access('A'), "");
  EXPECT_EQ(scan.access('B'), "");

  Trace trace(3);
  EXPECT_EQ(trace.access('A'), "");
  EXPECT_EQ(trace.access('B'), "");
  EXPECT_EQ(trace.access('C'), "");
  EXPECT_EQ(trace.access('D'), "A");
  EXPECT_EQ(trace.access('D'), "");
  EXPECT_EQ(trace.access('E'), "B");
  EXPECT_EQ(trace.access('B'), "C");
  EXPECT_EQ(trace.access('C'), "D");
  EXPECT_EQ(trace.access('D'), "E");
  Trace weighted(10);
  EXPECT_EQ(weighted.access('A', 6), "");
  EXPECT_EQ(weighted.access('B', 2), "");
  EXPECT_EQ(weighted.access('C', 2), "");
  EXPECT_EQ(weighted.access('C', 2), "");
  EXPECT_EQ(weighted.access('D', 7), "AB");
  EXPECT_EQ(weighted.access('A', 1), "");
  EXPECT_EQ(weighted.access('B', 2), "D");

  const auto disabled = make_arc(0);
  disabled->on_insert(Key{"tenant", "page"}, 1, 0.0);
  EXPECT_FALSE(disabled->victim("tenant", 0).has_value());
}

}
}
