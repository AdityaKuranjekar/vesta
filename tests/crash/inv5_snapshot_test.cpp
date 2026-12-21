// inv5_snapshot_test: blob reads stay consistent across snapshot, later commits and crash
#include <gtest/gtest.h>

#include "support/commit_harness.h"
#include "vesta/storage/manifest.h"

namespace vesta::storage {
namespace {

using Kind = session::Mutation::Kind;
using Reply = Result<session::MutationResult>;

Reply run(Engine& engine, session::Mutation m) {
  std::optional<Reply> out;
  engine.submit(std::move(m), [&](Reply r) { out = std::move(r); });
  while (engine.step_batch()) {
  }
  return std::move(*out);
}

TEST(INV_5, AcrossCrashAndSnapshot) {
  fs::CrashFs fs(33);
  std::array<std::byte, 16> uuid{};
  uuid[0] = std::byte{5};
  ASSERT_TRUE(format_store(fs, "s", uuid).ok());
  FakeClock clock;
  auto options = test::manual_options(clock);
  options.dir = "s";
  std::string big(options.blob_inline_threshold + 321, 'q');
  for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>('A' + i % 23);
  {
    auto opened = Engine::open(fs, options);
    ASSERT_TRUE(opened) << opened.error().msg;
    auto& engine = **opened;
    ASSERT_TRUE(run(engine, test::make_mutation(Kind::kCreate, "a", 0, 1)));
    ASSERT_TRUE(run(engine, test::make_mutation(Kind::kCommit, "a", 1, 2, big)));
    EXPECT_EQ(*engine.get_blob("t", "a", 2, "k", 0, 100, 50), big.substr(100, 50));
    ASSERT_TRUE(engine.snapshot_now().ok());
    ASSERT_TRUE(run(engine, test::make_mutation(Kind::kCommit, "a", 2, 3, "tail")));
    EXPECT_EQ(*engine.get_blob("t", "a", 2, "k", 0, 100, 50), big.substr(100, 50));
  }
  fs.crash();
  auto reopened = Engine::open(fs, options);
  ASSERT_TRUE(reopened) << reopened.error().msg;
  auto& engine = **reopened;
  EXPECT_EQ(engine.get("t", "a", std::nullopt, std::nullopt)->version, 3U);
  EXPECT_EQ(*engine.get_blob("t", "a", 2, "k", 0, 0, big.size()), big);
  EXPECT_EQ(engine.get_blob("t", "a", 3, "k", 0, 0, 1).error().code, Code::kInvalidArgument);
}

}
}