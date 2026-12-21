// blob_ops_test: GET_BLOB range, pinned version, hash verification and missing-blob errors
#include <gtest/gtest.h>

#include "net/gateway.h"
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

class RecordingPolicy final : public cache::CachePolicy {
 public:
  explicit RecordingPolicy(std::vector<cache::Hint>& hints) : hints_(hints) {}

  void on_insert(const cache::Key&, uint64_t, double) override {}
  void on_hit(const cache::Key&) override {}
  void on_hint(const std::string&, const std::string&, cache::Hint hint, int64_t) override {
    hints_.push_back(hint);
  }
  std::optional<cache::Key> victim(const std::string&, int64_t) override {
    return std::nullopt;
  }
  void on_erase(const cache::Key&) override {}

 private:
  std::vector<cache::Hint>& hints_;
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

  cache::CacheConfig quotas;
  quotas.per_tenant_quota = {{"t", 1U << 20}, {"other", 1U << 20}};
  std::vector<cache::Hint> hints;
  cache::Cache cache(quotas, [&] { return std::make_unique<RecordingPolicy>(hints); }, {}, {},
                     f.clock);
  net::Config config;
  config.wire.hint_ttl_ms = 100;
  const auto dispatch = net::engine_dispatch(e, &cache, config);
  const auto read = [&](std::string tenant, uint64_t offset, uint64_t length) {
    const auto raw =
        R"({"op":"GET_BLOB","session_id":"a","version":"2","key":"k","item_index":"0","offset":")" +
        std::to_string(offset) + R"(","length":")" + std::to_string(length) + R"("})";
    const auto request = net::parse_strict(raw, {});
    EXPECT_TRUE(request);
    std::string response;
    dispatch(net::Op::kGetBlob, *request, tenant, raw,
             [&](std::string reply) { response = std::move(reply); });
    return response;
  };
  EXPECT_EQ(read("t", 0, 10), net::encode_blob_slice(f.big.substr(0, 10)));
  EXPECT_EQ(read("t", 500, 100), net::encode_blob_slice(f.big.substr(500, 100)));
  EXPECT_EQ(read("other", 0, 10), net::encode_error(make_status(Code::kNotFound)));
  EXPECT_EQ(read("t", f.big.size() - 1, 2), net::encode_error(make_status(Code::kInvalidArgument)));
  EXPECT_EQ(cache.stats("t").misses, 1U);
  EXPECT_EQ(cache.stats("t").hits, 1U);
  EXPECT_EQ(cache.stats("other").misses, 0U);

  const auto submit_lifecycle = [&](std::string expected, char operation_id, std::string& reply) {
    const auto raw =
        R"({"op":"SET_LIFECYCLE","session_id":"a","expected_version":")" + expected +
        R"(","operation_id":")" + std::string(32, operation_id) + R"(","lifecycle":"WAITING_TOOL"})";
    const auto request = net::parse_strict(raw, {});
    ASSERT_TRUE(request);
    dispatch(net::Op::kSetLifecycle, *request, "t", raw,
             [&](std::string result) { reply = std::move(result); });
  };
  std::string reply;
  submit_lifecycle("2", 'a', reply);
  ASSERT_TRUE(e.step_batch());
  EXPECT_NE(reply.find("VERSION_CONFLICT"), std::string::npos);
  EXPECT_TRUE(hints.empty());

  reply.clear();
  submit_lifecycle("3", 'b', reply);
  EXPECT_TRUE(reply.empty());
  EXPECT_TRUE(hints.empty());
  ASSERT_TRUE(e.step_batch());
  EXPECT_NE(reply.find(R"("status":"OK")"), std::string::npos);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.back().lifecycle, session::Lifecycle::kWaitingTool);
  EXPECT_EQ(hints.back().version, 4U);
  EXPECT_EQ(hints.back().resume_at_ms, f.clock.now_ms() + 100);

  EXPECT_EQ(read("t", 500, 100), net::encode_blob_slice(f.big.substr(500, 100)));
  ASSERT_TRUE(run(e, test::make_mutation(Kind::kDelete, "a", 4, 4)));
  EXPECT_EQ(read("t", 0, 10), net::encode_error(make_status(Code::kNotFound)));
  EXPECT_EQ(cache.stats("t").hits, 2U);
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