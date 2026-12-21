// oracle_test: unit tests for durability oracle and reproducer helper
#include "support/oracle.cpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

#include "support/repro.cpp"

namespace vesta::test {
namespace {

OpId make_op_id(uint8_t tag) {
  OpId id{};
  id.fill(static_cast<std::byte>(tag));
  return id;
}

TEST(UT_ORACLE, AckedMustSurvive) {
  Oracle oracle;
  const OpId op1 = make_op_id(0x01);
  const OpId op2 = make_op_id(0x02);
  oracle.ack(op1, 1, 1);
  oracle.ack(op2, 2, 2);

  const auto ok_res = oracle.check({{op1, 1, 1}, {op2, 2, 2}});
  EXPECT_TRUE(ok_res.ok) << ok_res.message;

  const auto missing_res = oracle.check({{op1, 1, 1}});
  EXPECT_FALSE(missing_res.ok);
  EXPECT_NE(missing_res.message.find(Oracle::format_op_id(op2)), std::string::npos);

  const auto mismatch_ver = oracle.check({{op1, 1, 1}, {op2, 9, 2}});
  EXPECT_FALSE(mismatch_ver.ok);
  EXPECT_NE(mismatch_ver.message.find(Oracle::format_op_id(op2)), std::string::npos);

  const auto mismatch_seq = oracle.check({{op1, 1, 1}, {op2, 2, 3}});
  EXPECT_FALSE(mismatch_seq.ok);
  EXPECT_NE(mismatch_seq.message.find(Oracle::format_op_id(op2)), std::string::npos);
}

TEST(UT_ORACLE, ExtraOpsMustBeInflight) {
  Oracle oracle;
  const OpId acked = make_op_id(0x10);
  const OpId inflight_op = make_op_id(0x20);
  const OpId rogue_op = make_op_id(0x30);

  oracle.ack(acked, 1, 1);
  oracle.inflight(inflight_op);

  const auto ok_extra = oracle.check({{acked, 1, 1}, {inflight_op, 2, 2}});
  EXPECT_TRUE(ok_extra.ok) << ok_extra.message;

  const auto bad_extra = oracle.check({{acked, 1, 1}, {rogue_op, 2, 2}});
  EXPECT_FALSE(bad_extra.ok);
  EXPECT_NE(bad_extra.message.find(Oracle::format_op_id(rogue_op)), std::string::npos);
}

TEST(UT_ORACLE, PrefixBySeq) {
  Oracle oracle;
  const OpId op1 = make_op_id(0xa1);
  const OpId op2 = make_op_id(0xa2);
  const OpId op3 = make_op_id(0xa3);
  const OpId op4 = make_op_id(0xa4);

  oracle.ack(op1, 1, 1);
  oracle.inflight(op2);
  oracle.inflight(op3);
  oracle.inflight(op4);

  const auto ok_prefix = oracle.check({{op3, 3, 3}, {op1, 1, 1}, {op2, 2, 2}});
  EXPECT_TRUE(ok_prefix.ok) << ok_prefix.message;

  const auto gap_res = oracle.check({{op1, 1, 1}, {op2, 2, 2}, {op4, 4, 4}});
  EXPECT_FALSE(gap_res.ok);
  EXPECT_NE(gap_res.message.find("expected seq=3"), std::string::npos);
  EXPECT_NE(gap_res.message.find("got seq=4"), std::string::npos);

  const auto dup_seq = oracle.check({{op1, 1, 1}, {op2, 2, 2}, {op3, 3, 2}});
  EXPECT_FALSE(dup_seq.ok);
  EXPECT_NE(dup_seq.message.find("expected seq=3"), std::string::npos);
}

TEST(UT_REPRO_LINE, PrintsReproCommand) {
  const char* argv_eq[] = {"vesta_tests", "--seed=4242"};
  EXPECT_EQ(resolve_seed(2, argv_eq, 7), 4242U);

  const char* argv_sep[] = {"vesta_tests", "--seed", "99"};
  EXPECT_EQ(resolve_seed(3, argv_sep, 7), 99U);

  const char* argv_none[] = {"vesta_tests"};
  EXPECT_EQ(parse_seed_from_args(1, argv_none), std::nullopt);
  EXPECT_EQ(parse_seed_value("abc"), std::nullopt);
  EXPECT_EQ(parse_seed_value(""), std::nullopt);

  const char* prev_env = std::getenv("VESTA_SEED");
  const std::string saved_env = prev_env != nullptr ? prev_env : "";
  const bool had_env = prev_env != nullptr;
  ASSERT_EQ(setenv("VESTA_SEED", "777", 1), 0);
  EXPECT_EQ(parse_seed_from_env(), 777U);
  EXPECT_EQ(current_seed(7), 777U);
  EXPECT_EQ(resolve_seed(1, argv_none, 7), 777U);
  EXPECT_EQ(resolve_seed(2, argv_eq, 7), 4242U);
  if (had_env) {
    ASSERT_EQ(setenv("VESTA_SEED", saved_env.c_str(), 1), 0);
  } else {
    ASSERT_EQ(unsetenv("VESTA_SEED"), 0);
  }

  std::ostringstream oss;
  {
    ReproGuard guard(1337, "asan", "INV-1", &oss);
    EXPECT_TRUE(oss.str().empty());

    const ::testing::TestPartResult pass_part(::testing::TestPartResult::kSuccess, "file.cpp", 1,
                                              "ok");
    guard.listener().OnTestPartResult(pass_part);
    EXPECT_TRUE(oss.str().empty());

    const ::testing::TestPartResult fail_part(::testing::TestPartResult::kNonFatalFailure,
                                              "file.cpp", 2, "boom");
    guard.listener().OnTestPartResult(fail_part);
    guard.listener().OnTestPartResult(fail_part);
  }

  EXPECT_EQ(oss.str(), "REPRO: ctest --preset asan -R 'INV-1' -- --seed=1337\n");
}

}  // namespace
}  // namespace vesta::test
