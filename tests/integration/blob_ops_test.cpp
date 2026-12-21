// blob_ops_test: GET_BLOB range, pinned version, hash verification and missing-blob errors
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

std::string blob_file(fs::Fs& fs) {
  const auto prefixes = fs.list("s/blobs/0");
  if (!prefixes || prefixes->empty()) return {};
  const auto names = fs.list("s/blobs/0/" + prefixes->front());
  if (!names || names->empty()) return {};
  return "s/blobs/0/" + prefixes->front() + "/" + names->front();
}

struct Fixture {
  fs::CrashFs fs{21};
  FakeClock clock;
  Options options = test::manual_options(clock);
  std::unique_ptr<Engine> engine;
  std::string big;

  Fixture() {
    std::array<std::byte, 16> uuid{};
    uuid[0] = std::byte{3};
    EXPECT_TRUE(format_store(fs, "s", uuid).ok());
    options.dir = "s";
    big.assign(options.blob_inline_threshold + 1000, 'a');
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>('a' + i % 26);
    auto opened = Engine::open(fs, options);
    EXPECT_TRUE(opened);
    engine = std::move(*opened);
    EXPECT_TRUE(run(*engine, test::make_mutation(Kind::kCreate, "a", 0, 1)));
    EXPECT_TRUE(run(*engine, test::make_mutation(Kind::kCommit, "a", 1, 2, big)));
    EXPECT_TRUE(run(*engine, test::make_mutation(Kind::kCommit, "a", 2, 3, "small")));
  }
};

TEST(IT_OPS, GetBlobRange) {
  Fixture f;
  auto& e = *f.engine;
  EXPECT_EQ(*e.get_blob("t", "a", 2, "k", 0, 0, 10), f.big.substr(0, 10));
  EXPECT_EQ(*e.get_blob("t", "a", 2, "k", 0, 500, 100), f.big.substr(500, 100));
  EXPECT_EQ(*e.get_blob("t", "a", 2, "k", 0, f.big.size() - 5, 5), f.big.substr(f.big.size() - 5));
  EXPECT_EQ(*e.get_blob("t", "a", 2, "k", 0, f.big.size(), 0), "");
  EXPECT_EQ(*e.get_blob("t", "a", 2, "k", 0, 0, f.big.size()), f.big);

  EXPECT_EQ(e.get_blob("t", "a", 2, "k", 0, f.big.size() - 1, 2).error().code,
            Code::kInvalidArgument);
  EXPECT_EQ(e.get_blob("t", "a", 2, "k", 0, f.big.size() + 1, 0).error().code,
            Code::kInvalidArgument);
  EXPECT_EQ(e.get_blob("t", "a", 2, "k", 0, UINT64_MAX, 2).error().code, Code::kInvalidArgument);
  EXPECT_EQ(e.get_blob("t", "a", 3, "k", 0, 0, 1).error().code, Code::kInvalidArgument);
  EXPECT_EQ(e.get_blob("t", "a", 2, "k", 1, 0, 1).error().code, Code::kNotFound);
  EXPECT_EQ(e.get_blob("t", "a", 2, "other", 0, 0, 1).error().code, Code::kNotFound);
  EXPECT_EQ(e.get_blob("t", "a", 9, "k", 0, 0, 1).error().code, Code::kNotFound);
  EXPECT_EQ(e.get_blob("t", "missing", 2, "k", 0, 0, 1).error().code, Code::kNotFound);
  EXPECT_EQ(e.get_blob("other", "a", 2, "k", 0, 0, 1).error().code, Code::kNotFound);
}

TEST(IT_OPS, GetBlobVerifiesHashOnRead) {
  Fixture f;
  const auto path = f.fs.exists(blob_file(f.fs)).value_or(false) ? blob_file(f.fs) : std::string();
  ASSERT_FALSE(path.empty());
  auto file = f.fs.open(path, fs::OpenMode::kReadWrite);
  ASSERT_TRUE(file);
  const std::array<std::byte, 1> flipped{std::byte{'!'}};
  ASSERT_TRUE(fs::write_all(**file, 7, flipped).ok());
  auto got = f.engine->get_blob("t", "a", 2, "k", 0, 0, 10);
  ASSERT_FALSE(got);
  EXPECT_EQ(got.error().code, Code::kCorruption);
}

TEST(IT_OPS, GetBlobMissingFileIsError) {
  Fixture f;
  ASSERT_TRUE(f.fs.unlink(blob_file(f.fs)).ok());
  auto got = f.engine->get_blob("t", "a", 2, "k", 0, 0, 10);
  ASSERT_FALSE(got);
  EXPECT_EQ(got.error().code, Code::kCorruption);
}

TEST(IT_OPS, GetBlobTruncatedFileIsError) {
  Fixture f;
  auto file = f.fs.open(blob_file(f.fs), fs::OpenMode::kReadWrite);
  ASSERT_TRUE(file);
  ASSERT_TRUE((*file)->truncate(10).ok());
  EXPECT_EQ(f.engine->get_blob("t", "a", 2, "k", 0, 0, 1).error().code, Code::kCorruption);
}

}
}