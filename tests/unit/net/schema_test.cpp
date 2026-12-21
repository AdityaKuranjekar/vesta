// schema_test: unit tests for request schemas, mutation mapping and encoders
// SPEC: spec.md#client-wire-protocol-v1
#include "vesta/net/schema.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "vesta/net/json.h"

namespace vesta::net {
namespace {

constexpr std::string_view kOpIdHex = "0123456789abcdef0011223344556677";

JsonValue must_parse(std::string_view text) {
  auto r = parse_strict(text, JsonLimits{});
  EXPECT_TRUE(r.has_value()) << text;
  return std::move(*r);
}

std::string hex_of(std::span<const std::byte> bytes) {
  constexpr std::string_view kHex = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (std::byte b : bytes) {
    const uint8_t u = static_cast<uint8_t>(b);
    out.push_back(kHex[(u >> 4U) & 0x0FU]);
    out.push_back(kHex[u & 0x0FU]);
  }
  return out;
}

TEST(UT_SCHEMA, ParseOpAllValidOps) {
  EXPECT_EQ(*parse_op(must_parse(R"({"op":"AUTH","tenant_id":"t1","token":"tok"})")), Op::kAuth);
  EXPECT_EQ(
      *parse_op(must_parse(
          R"({"op":"CREATE","session_id":"s1","expected_version":"0","operation_id":"0123456789abcdef0011223344556677"})")),
      Op::kCreate);
  EXPECT_EQ(
      *parse_op(must_parse(
          R"({"op":"DELETE","session_id":"s1","expected_version":"3","operation_id":"0123456789abcdef0011223344556677"})")),
      Op::kDelete);
  EXPECT_EQ(
      *parse_op(must_parse(
          R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[]})")),
      Op::kCommit);
  EXPECT_EQ(
      *parse_op(must_parse(
          R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[],"checkpoint":{"action":"bind","name":"c1"}})")),
      Op::kCommit);
  EXPECT_EQ(
      *parse_op(must_parse(
          R"({"op":"SET_LIFECYCLE","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","lifecycle":"RUNNING"})")),
      Op::kSetLifecycle);
  EXPECT_EQ(
      *parse_op(must_parse(
          R"({"op":"SET_LIFECYCLE","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","lifecycle":"WAITING_TOOL","expected_resume_at":1700000000000})")),
      Op::kSetLifecycle);
  EXPECT_EQ(*parse_op(must_parse(R"({"op":"GET","session_id":"s1"})")), Op::kGet);
  EXPECT_EQ(*parse_op(must_parse(R"({"op":"GET","session_id":"s1","version":"2"})")), Op::kGet);
  EXPECT_EQ(*parse_op(must_parse(R"({"op":"GET","session_id":"s1","checkpoint":"cp1"})")),
            Op::kGet);
  EXPECT_EQ(
      *parse_op(must_parse(
          R"({"op":"GET_BLOB","session_id":"s1","version":"2","key":"k","item_index":"0","offset":"10","length":"64"})")),
      Op::kGetBlob);
  EXPECT_EQ(*parse_op(must_parse(R"({"op":"HEALTH"})")), Op::kHealth);
  EXPECT_EQ(*parse_op(must_parse(R"({"op":"STATS"})")), Op::kStats);
}

TEST(UT_SCHEMA, ParseOpRejectsInvalidAndUnknownFields) {
  EXPECT_EQ(parse_op(JsonValue::make_array({})).error().code, Code::kInvalidArgument);
  for (
      std::string_view bad : {
          std::string_view{R"({})"},
          std::string_view{R"({"op":123})"},
          std::string_view{R"({"op":"NOPE"})"},
          std::string_view{R"({"op":"AUTH","tenant_id":"t1"})"},
          std::string_view{R"({"op":"AUTH","tenant_id":"t1","token":"x","extra":1})"},
          std::string_view{R"({"op":"HEALTH","extra":true})"},
          std::string_view{R"({"op":"STATS","tenant_id":"t1"})"},
          std::string_view{R"({"op":"GET","session_id":"s1","version":"1","checkpoint":"c"})"},
          std::string_view{R"({"op":"GET","session_id":"s1","version":"01"})"},
          std::string_view{R"({"op":"GET","session_id":"s1","version":1})"},
          std::string_view{
              R"({"op":"GET_BLOB","session_id":"s1","version":"2","key":"k","item_index":"01","offset":"0","length":"1"})"},
          std::string_view{
              R"({"op":"GET_BLOB","session_id":"s1","version":"2","key":"k","item_index":"0","offset":"0"})"},
          std::string_view{
              R"({"op":"CREATE","session_id":"s1","expected_version":0,"operation_id":"0123456789abcdef0011223344556677"})"},
          std::string_view{
              R"({"op":"SET_LIFECYCLE","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","lifecycle":"WAITING_TOOL","expected_resume_at":"123"})"},
      }) {
    auto res = parse_op(must_parse(bad));
    ASSERT_FALSE(res.has_value()) << bad;
    EXPECT_EQ(res.error().code, Code::kInvalidArgument) << bad;
  }
}

TEST(UT_SCHEMA, RequestToMutationCreateAndDelete) {
  const std::string create_raw =
      R"({"op":"CREATE","session_id":"sess-1","expected_version":"0","operation_id":"0123456789abcdef0011223344556677"})";
  auto create_mut = request_to_mutation(must_parse(create_raw), "tenant-a", "abc");
  ASSERT_TRUE(create_mut.has_value());
  EXPECT_EQ(create_mut->kind, session::Mutation::Kind::kCreate);
  EXPECT_EQ(create_mut->tenant, "tenant-a");
  EXPECT_EQ(create_mut->session, "sess-1");
  EXPECT_EQ(create_mut->expected_version, 0ULL);
  EXPECT_EQ(hex_of(create_mut->op_id), kOpIdHex);
  EXPECT_EQ(hex_of(create_mut->request_fingerprint),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  const std::string del_raw =
      R"({"op":"DELETE","session_id":"sess-1","expected_version":"42","operation_id":"0123456789abcdef0011223344556677"})";
  auto del_mut = request_to_mutation(must_parse(del_raw), "tenant-b", "");
  ASSERT_TRUE(del_mut.has_value());
  EXPECT_EQ(del_mut->kind, session::Mutation::Kind::kDelete);
  EXPECT_EQ(del_mut->tenant, "tenant-b");
  EXPECT_EQ(del_mut->expected_version, 42ULL);
  EXPECT_EQ(hex_of(del_mut->request_fingerprint),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(UT_SCHEMA, RequestToMutationCommitAndCheckpoint) {
  const std::string commit_raw =
      R"({"op":"COMMIT","session_id":"s1","expected_version":"5","operation_id":"0123456789abcdef0011223344556677","patches":[{"kind":"set","key":"k1","value":"Zm9v"},{"kind":"append","key":"k2","value":"AAEC"},{"kind":"delete-key","key":"k3"}],"checkpoint":{"action":"bind","name":"cp-1"}})";
  auto m = request_to_mutation(must_parse(commit_raw), "t1", commit_raw);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, session::Mutation::Kind::kCommit);
  EXPECT_EQ(m->expected_version, 5ULL);
  ASSERT_EQ(m->patches.size(), 3U);

  EXPECT_EQ(m->patches[0].kind, session::Patch::Kind::kSet);
  EXPECT_EQ(m->patches[0].key, "k1");
  ASSERT_TRUE(m->patches[0].value.has_value());
  EXPECT_EQ(std::get<std::string>(m->patches[0].value->v), "foo");

  EXPECT_EQ(m->patches[1].kind, session::Patch::Kind::kAppend);
  EXPECT_EQ(m->patches[1].key, "k2");
  ASSERT_TRUE(m->patches[1].value.has_value());
  const std::string expected_bin("\x00\x01\x02", 3);
  EXPECT_EQ(std::get<std::string>(m->patches[1].value->v), expected_bin);

  EXPECT_EQ(m->patches[2].kind, session::Patch::Kind::kDeleteKey);
  EXPECT_EQ(m->patches[2].key, "k3");
  EXPECT_FALSE(m->patches[2].value.has_value());

  ASSERT_TRUE(m->checkpoint.has_value());
  EXPECT_EQ(m->checkpoint->kind, session::CheckpointAction::Kind::kBind);
  EXPECT_EQ(m->checkpoint->name, "cp-1");

  const std::string drop_raw =
      R"({"op":"COMMIT","session_id":"s1","expected_version":"6","operation_id":"0123456789abcdef0011223344556677","patches":[],"checkpoint":{"action":"drop","name":"cp-1"}})";
  auto m_drop = request_to_mutation(must_parse(drop_raw), "t1", drop_raw);
  ASSERT_TRUE(m_drop.has_value());
  ASSERT_TRUE(m_drop->checkpoint.has_value());
  EXPECT_EQ(m_drop->checkpoint->kind, session::CheckpointAction::Kind::kDrop);

  for (
      std::string_view bad : {
          std::string_view{
              R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[{"kind":"set","key":"k"}]})"},
          std::string_view{
              R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[{"kind":"delete-key","key":"k","value":"Zg=="}]})"},
          std::string_view{
              R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[{"kind":"bogus","key":"k"}]})"},
          std::string_view{
              R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[{"kind":"set","key":"k","value":"Zg"}]})"},
          std::string_view{
              R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[{"kind":"set","key":"k","value":"Zg==","extra":1}]})"},
          std::string_view{
              R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[],"checkpoint":{"action":"other","name":"c"}})"},
          std::string_view{
              R"({"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"0123456789abcdef0011223344556677","patches":[],"checkpoint":{"action":"bind","name":"c","extra":1}})"},
      }) {
    auto err = request_to_mutation(must_parse(bad), "t1", bad);
    ASSERT_FALSE(err.has_value()) << bad;
    EXPECT_EQ(err.error().code, Code::kInvalidArgument) << bad;
  }
}

TEST(UT_SCHEMA, RequestToMutationSetLifecycle) {
  const std::string wt_raw =
      R"({"op":"SET_LIFECYCLE","session_id":"s1","expected_version":"2","operation_id":"0123456789abcdef0011223344556677","lifecycle":"WAITING_TOOL","expected_resume_at":1700000000123})";
  auto wt = request_to_mutation(must_parse(wt_raw), "t1", wt_raw);
  ASSERT_TRUE(wt.has_value());
  EXPECT_EQ(wt->kind, session::Mutation::Kind::kSetLifecycle);
  EXPECT_EQ(wt->lifecycle, session::Lifecycle::kWaitingTool);
  EXPECT_EQ(wt->expected_resume_at_ms, 1700000000123LL);

  for (const auto& [name, expected] :
       std::array<std::pair<std::string_view, session::Lifecycle>, 4>{{
           {"IDLE", session::Lifecycle::kIdle},
           {"RUNNING", session::Lifecycle::kRunning},
           {"WAITING_TOOL", session::Lifecycle::kWaitingTool},
           {"COMPLETE", session::Lifecycle::kComplete},
       }}) {
    const std::string raw =
        std::string(
            R"({"op":"SET_LIFECYCLE","session_id":"s1","expected_version":"2","operation_id":"0123456789abcdef0011223344556677","lifecycle":")") +
        std::string(name) + "\"}";
    auto m = request_to_mutation(must_parse(raw), "t1", raw);
    ASSERT_TRUE(m.has_value()) << name;
    EXPECT_EQ(m->lifecycle, expected);
    EXPECT_FALSE(m->expected_resume_at_ms.has_value());
  }

  for (
      std::string_view bad : {
          std::string_view{
              R"({"op":"SET_LIFECYCLE","session_id":"s1","expected_version":"2","operation_id":"0123456789abcdef0011223344556677","lifecycle":"PAUSED"})"},
          std::string_view{
              R"({"op":"SET_LIFECYCLE","session_id":"s1","expected_version":"2","operation_id":"0123456789abcdef0011223344556677","lifecycle":"RUNNING","expected_resume_at":100})"},
      }) {
    auto err = request_to_mutation(must_parse(bad), "t1", bad);
    ASSERT_FALSE(err.has_value()) << bad;
    EXPECT_EQ(err.error().code, Code::kInvalidArgument) << bad;
  }
}

TEST(UT_SCHEMA, RequestToMutationRejectsBadInputs) {
  for (
      std::string_view bad : {
          std::string_view{R"({"op":"HEALTH"})"},
          std::string_view{R"({"op":"GET","session_id":"s1"})"},
          std::string_view{
              R"({"op":"CREATE","session_id":"s1","expected_version":"01","operation_id":"0123456789abcdef0011223344556677"})"},
          std::string_view{
              R"({"op":"CREATE","session_id":"s1","expected_version":"0","operation_id":"0123456789ABCDEF0011223344556677"})"},
          std::string_view{
              R"({"op":"CREATE","session_id":"s1","expected_version":"0","operation_id":"012345"})"},
          std::string_view{
              R"({"op":"CREATE","session_id":"s1","expected_version":"0","operation_id":"zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz"})"},
      }) {
    auto err = request_to_mutation(must_parse(bad), "t1", bad);
    ASSERT_FALSE(err.has_value()) << bad;
    EXPECT_EQ(err.error().code, Code::kInvalidArgument) << bad;
  }
}

TEST(UT_SCHEMA, EncodeResponsesAndErrors) {
  const std::string conflict = encode_error(make_status(Code::kVersionConflict, "mismatch", 7ULL));
  EXPECT_EQ(conflict,
            R"({"status":"VERSION_CONFLICT","current_version":"7","message":"mismatch"})");
  EXPECT_TRUE(parse_strict(conflict, JsonLimits{}).has_value());

  const std::string not_found = encode_error(make_status(Code::kNotFound, "missing \"s1\""));
  EXPECT_EQ(not_found, R"({"status":"NOT_FOUND","message":"missing \"s1\""})");
  EXPECT_TRUE(parse_strict(not_found, JsonLimits{}).has_value());

  const session::MutationResult mr{std::numeric_limits<uint64_t>::max(), 99ULL};
  const std::string mut_ok = encode_mutation_ok(mr);
  EXPECT_EQ(mut_ok,
            R"({"status":"OK","result":{"version":"18446744073709551615","wal_seq":"99"}})");
  EXPECT_TRUE(parse_strict(mut_ok, JsonLimits{}).has_value());

  session::Version ver;
  ver.version = 3;
  ver.lifecycle = session::Lifecycle::kWaitingTool;
  ver.expected_resume_at_ms = 1700000000500LL;
  ver.updated_at_ms = 1700000000000LL;
  session::BlobRef ref;
  for (size_t i = 0; i < ref.sha256.size(); ++i) {
    ref.sha256[i] = static_cast<std::byte>(i);
  }
  ref.length = 65536;
  ver.state["a"] = {session::Item{std::string("foo")}, session::Item{ref}};
  ver.state["b"] = {};

  const std::string get_ok = encode_get_ok(ver);
  EXPECT_EQ(
      get_ok,
      R"({"status":"OK","result":{"version":"3","state":{"a":[{"inline":"Zm9v"},{"blob":"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f","length":"65536"}],"b":[]},"lifecycle":"WAITING_TOOL","expected_resume_at":1700000000500,"updated_at":1700000000000}})");
  EXPECT_TRUE(parse_strict(get_ok, JsonLimits{}).has_value());

  ver.expected_resume_at_ms.reset();
  ver.lifecycle = session::Lifecycle::kIdle;
  ver.state.clear();
  const std::string get_min = encode_get_ok(ver);
  EXPECT_EQ(
      get_min,
      R"({"status":"OK","result":{"version":"3","state":{},"lifecycle":"IDLE","updated_at":1700000000000}})");
  EXPECT_TRUE(parse_strict(get_min, JsonLimits{}).has_value());

  const std::string bin("\x00\x01\x02", 3);
  EXPECT_EQ(encode_blob_slice(bin), R"({"status":"OK","result":{"data":"AAEC"}})");
  EXPECT_EQ(encode_blob_slice(""), R"({"status":"OK","result":{"data":""}})");

  EXPECT_EQ(encode_health(true), R"({"status":"OK","result":{"ready":true}})");
  EXPECT_EQ(encode_health(false), R"({"status":"OK","result":{"ready":false}})");
}

}  // namespace
}  // namespace vesta::net
