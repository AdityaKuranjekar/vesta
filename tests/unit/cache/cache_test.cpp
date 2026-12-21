// cache_test: verify tenant accounting, isolation, and reloads
#include "vesta/cache/cache.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <stdexcept>

#include <gtest/gtest.h>

namespace vesta::cache {
namespace {

class FifoPolicy final : public CachePolicy {
 public:
  void on_insert(const Key& key, uint64_t, double) override { keys_.push_back(key); }
  void on_hit(const Key&) override {}
  void on_hint(const std::string&, const std::string&, Hint, int64_t) override {}
  std::optional<Key> victim(const std::string&, int64_t) override {
    if (keys_.empty()) {
      return std::nullopt;
    }
    return keys_.front();
  }
  void on_erase(const Key& key) override { std::erase(keys_, key); }

 private:
  std::deque<Key> keys_;
};

auto fifo() { return std::make_unique<FifoPolicy>(); }

TEST(INV_12, OverheadCharged) {
  FakeClock clock;
  const Loader load = [](const Key& key) { return std::string(key.version, 'x'); };
  EXPECT_THROW((Cache({1024, {{"a", 1024}}, 1}, fifo, load, {}, clock)),
               std::invalid_argument);
  EXPECT_THROW((Cache({1024, {}, 1025}, fifo, load, {}, clock)), std::invalid_argument);

  Cache cache({1024, {{"a", 1000}}, 24}, fifo, load, {}, clock);
  const Key small{"a", std::string(40, 's'), 64};
  ASSERT_TRUE(cache.get(small));
  const auto before = cache.stats("a");
  EXPECT_EQ(before.reserved, 1000);
  EXPECT_GE(before.occupied, 64 + 40 + 2 * 16);
  EXPECT_LE(before.occupied, before.reserved);

  const auto bypass = cache.get(Key{"a", "", 999});
  ASSERT_TRUE(bypass);
  EXPECT_EQ((*bypass)->size(), 999);
  EXPECT_EQ(cache.stats("a").occupied, before.occupied);
  EXPECT_EQ(cache.stats("a").evictions, 0);
  ASSERT_TRUE(cache.get(small));
  EXPECT_EQ(cache.stats("a").hits, 1);
}

TEST(INV_12, NoisyTenant) {
  FakeClock clock;
  int factories = 0;
  Cache cache({1024, {{"a", 480}, {"b", 480}}, 64},
              [&] { ++factories; return fifo(); },
              [](const Key& key) { return std::string(128, key.tenant.front()); }, {}, clock);
  EXPECT_EQ(factories, 2);
  const Key quiet{"b", "session", 1};
  ASSERT_TRUE(cache.get(quiet));
  const auto quiet_bytes = cache.stats("b").occupied;
  for (uint64_t version = 0; version < 32; ++version) {
    const auto value = cache.get(Key{"a", "session", version});
    ASSERT_TRUE(value);
    EXPECT_EQ(**value, std::string(128, 'a'));
    EXPECT_LE(cache.stats("a").occupied, 480);
  }
  EXPECT_GT(cache.stats("a").evictions, 0);
  const auto hit = cache.get(quiet);
  ASSERT_TRUE(hit);
  EXPECT_EQ(**hit, std::string(128, 'b'));
  EXPECT_EQ(cache.stats("b").hits, 1);
  EXPECT_EQ(cache.stats("b").evictions, 0);
  EXPECT_EQ(cache.stats("b").occupied, quiet_bytes);
}

TEST(INV_12, ReloadSameBytes) {
  FakeClock clock;
  const std::string binary = std::string(128, '\0') + "blob";
  const auto close_file = [](std::FILE* file) { std::fclose(file); };
  std::unique_ptr<std::FILE, decltype(close_file)> backing(std::tmpfile(), close_file);
  ASSERT_NE(backing, nullptr);
  const auto first_blob = binary + '\1';
  const auto second_blob = binary + '\2';
  ASSERT_EQ(std::fwrite(first_blob.data(), 1, first_blob.size(), backing.get()), first_blob.size());
  ASSERT_EQ(std::fwrite(second_blob.data(), 1, second_blob.size(), backing.get()), second_blob.size());
  ASSERT_EQ(std::fflush(backing.get()), 0);

  int reads = 0;
  Cache cache({512, {{"a", 384}}, 128}, fifo,
              [&](const Key& key) -> Result<std::string> {
                ++reads;
                std::string bytes(first_blob.size(), '\0');
                const auto offset = static_cast<long>((key.version - 1) * bytes.size());
                if (std::fseek(backing.get(), offset, SEEK_SET) != 0 ||
                    std::fread(bytes.data(), 1, bytes.size(), backing.get()) != bytes.size()) {
                  return make_error(Code::kIoError);
                }
                return bytes;
              }, {}, clock);
  const Key original{"a", "session", 1};
  const auto first = cache.get(original);
  ASSERT_TRUE(first);
  ASSERT_TRUE(cache.get(Key{"a", "session", 2}));
  const auto reloaded = cache.get(original);
  ASSERT_TRUE(reloaded);
  EXPECT_EQ(**first, first_blob);
  EXPECT_EQ(**reloaded, **first);
  EXPECT_EQ(reads, 3);
  EXPECT_EQ(cache.stats("a").evictions, 2);
}

}
}
