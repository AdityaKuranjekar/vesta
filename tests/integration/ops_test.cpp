// ops_test: every wire op happy path, the error table and pipelining against an in-process daemon
#include <gtest/gtest.h>

#include "support/client.h"

namespace vesta::test {
namespace {

std::string create(const std::string& session, uint64_t op) {
  return R"({"op":"CREATE","session_id":")" + session + R"(","expected_version":"0","operation_id":")" +
         op_id(op) + R"("})";
}

std::string commit(const std::string& session, uint64_t expected, uint64_t op,
                   const std::string& value, const std::string& key = "k") {
  return R"({"op":"COMMIT","session_id":")" + session + R"(","expected_version":")" +
         std::to_string(expected) + R"(","operation_id":")" + op_id(op) +
         R"(","patches":[{"kind":"set","key":")" + key + R"(","value":")" + b64(value) + R"("}]})";
}

std::string get(const std::string& session) {
  return R"({"op":"GET","session_id":")" + session + R"("})";
}

TEST(IT_OPS, HappyPaths) {
  Daemon daemon;
  Client client(daemon.port());
  const auto auth = client.auth("acme", "test-secret");
  ASSERT_EQ(status_of(auth), "OK");
  EXPECT_FALSE(field_of(auth, "retry_horizon_records").empty());

  auto health = client.call(R"({"op":"HEALTH"})");
  EXPECT_EQ(health, net::encode_health(true));

  auto created = client.call(create("s1", 1));
  ASSERT_EQ(status_of(created), "OK");
  EXPECT_EQ(field_of(created, "version"), "1");

  auto committed = client.call(commit("s1", 1, 2, "hello"));
  ASSERT_EQ(status_of(committed), "OK");
  EXPECT_EQ(field_of(committed, "version"), "2");
  EXPECT_FALSE(field_of(committed, "wal_seq").empty());

  auto got = client.call(get("s1"));
  ASSERT_EQ(status_of(got), "OK");
  EXPECT_EQ(field_of(got, "version"), "2");
  EXPECT_EQ(field_of(got, "lifecycle"), "IDLE");
  EXPECT_NE(got.find(R"("inline":")" + b64("hello") + '"'), std::string::npos);

  auto old = client.call(R"({"op":"GET","session_id":"s1","version":"1"})");
  EXPECT_EQ(status_of(old), "OK");
  EXPECT_EQ(field_of(old, "version"), "1");

  auto appended = client.call(
      R"({"op":"COMMIT","session_id":"s1","expected_version":"2","operation_id":")" + op_id(3) +
      R"(","patches":[{"kind":"append","key":"k","value":")" + b64("!") +
      R"("}],"checkpoint":{"action":"bind","name":"cp"}})");
  ASSERT_EQ(status_of(appended), "OK");
  auto by_checkpoint = client.call(R"({"op":"GET","session_id":"s1","checkpoint":"cp"})");
  ASSERT_EQ(status_of(by_checkpoint), "OK");
  EXPECT_EQ(field_of(by_checkpoint, "version"), "3");

  auto removed = client.call(
      R"({"op":"COMMIT","session_id":"s1","expected_version":"3","operation_id":")" + op_id(4) +
      R"(","patches":[{"kind":"delete-key","key":"k"}]})");
  EXPECT_EQ(status_of(removed), "OK");

  auto lifecycle = client.call(
      R"({"op":"SET_LIFECYCLE","session_id":"s1","expected_version":"4","operation_id":")" +
      op_id(5) + R"(","lifecycle":"RUNNING"})");
  ASSERT_EQ(status_of(lifecycle), "OK");
  EXPECT_EQ(field_of(client.call(get("s1")), "lifecycle"), "RUNNING");

  auto stats = client.call(R"({"op":"STATS"})");
  ASSERT_EQ(status_of(stats), "OK");
  EXPECT_EQ(field_of(stats, "sessions"), "1");

  auto deleted = client.call(
      R"({"op":"DELETE","session_id":"s1","expected_version":"5","operation_id":")" + op_id(6) +
      R"("})");
  ASSERT_EQ(status_of(deleted), "OK");
  EXPECT_EQ(status_of(client.call(get("s1"))), "NOT_FOUND");
}

TEST(INV_7, Pipelining) {
  Daemon daemon;
  Client client(daemon.port());
  ASSERT_EQ(status_of(client.auth("acme", "test-secret")), "OK");
  std::vector<std::byte> burst;
  std::vector<std::string> requests = {create("p", 1), commit("p", 1, 2, "a"),
                                       commit("p", 2, 3, "b"), get("p"),
                                       R"({"op":"HEALTH"})"};
  const uint64_t first_id = 100;
  for (size_t i = 0; i < requests.size(); ++i) {
    auto bytes = net::encode_frame(
        {net::kProtocolVersion, net::kKindRequest, first_id + i, requests[i]});
    burst.insert(burst.end(), bytes.begin(), bytes.end());
  }
  client.send_raw(burst);
  for (size_t i = 0; i < requests.size(); ++i) {
    net::Frame frame;
    ASSERT_TRUE(client.recv(frame)) << i;
    EXPECT_EQ(frame.kind, net::kKindResponse);
    EXPECT_EQ(frame.request_id, first_id + i);
    EXPECT_EQ(status_of(frame.json), "OK") << i;
    if (i == 3) {
      EXPECT_EQ(field_of(frame.json, "version"), "3");
    }
  }
}

TEST(INV_7, ErrorTable) {
  Daemon daemon;
  Client client(daemon.port());
  ASSERT_EQ(status_of(client.auth("acme", "test-secret")), "OK");
  ASSERT_EQ(status_of(client.call(create("e", 1))), "OK");
  ASSERT_EQ(status_of(client.call(commit("e", 1, 2, "x"))), "OK");

  struct Row {
    std::string request;
    std::string status;
  };
  const std::vector<Row> rows = {
      {R"({"op":"NOPE"})", "INVALID_ARGUMENT"},
      {R"({"op":"HEALTH","extra":"1"})", "INVALID_ARGUMENT"},
      {R"({"op":"HEALTH","op":"HEALTH"})", "INVALID_ARGUMENT"},
      {R"([1])", "INVALID_ARGUMENT"},
      {R"({"op":"GET","session_id":"e","version":"1","checkpoint":"c"})", "INVALID_ARGUMENT"},
      {R"({"op":"GET","session_id":"e","version":"01"})", "INVALID_ARGUMENT"},
      {R"({"op":"CREATE","session_id":"z","expected_version":"0","operation_id":"XYZ"})",
       "INVALID_ARGUMENT"},
      {create("e", 50), "ALREADY_EXISTS"},
      {get("missing"), "NOT_FOUND"},
      {R"({"op":"GET","session_id":"e","version":"99"})", "NOT_FOUND"},
      {commit("e", 7, 51, "y"), "VERSION_CONFLICT"},
      {commit("e", 2, 2, "different"), "OP_ID_REUSED"},
      {R"({"op":"AUTH","tenant_id":"acme","token":"test-secret"})", "UNAUTHENTICATED"},
  };
  for (const auto& row : rows) {
    Client fresh(daemon.port());
    ASSERT_EQ(status_of(fresh.auth("acme", "test-secret")), "OK");
    const auto response = fresh.call(row.request);
    EXPECT_EQ(status_of(response), row.status) << row.request;
    if (row.status == "UNAUTHENTICATED") {
      EXPECT_TRUE(fresh.closed_by_peer());
    }
  }

  auto conflict = client.call(commit("e", 7, 52, "y"));
  EXPECT_EQ(field_of(conflict, "current_version"), "2");

  auto replay = client.call(commit("e", 1, 2, "x"));
  EXPECT_EQ(status_of(replay), "OK");
  EXPECT_EQ(field_of(replay, "version"), "2");

  Client early(daemon.port());
  EXPECT_EQ(status_of(early.call(get("e"))), "UNAUTHENTICATED");
  EXPECT_TRUE(early.closed_by_peer());

  Client wrong_version(daemon.port());
  auto frame = net::encode_frame({2, net::kKindRequest, 1, R"({"op":"HEALTH"})"});
  wrong_version.send_raw(frame);
  net::Frame reply;
  ASSERT_TRUE(wrong_version.recv(reply));
  EXPECT_EQ(status_of(reply.json), "UNSUPPORTED_VERSION");
  EXPECT_TRUE(wrong_version.closed_by_peer());

  Client wrong_kind(daemon.port());
  wrong_kind.send_raw(net::encode_frame({net::kProtocolVersion, 9, 1, R"({"op":"HEALTH"})"}));
  ASSERT_TRUE(wrong_kind.recv(reply));
  EXPECT_EQ(status_of(reply.json), "BAD_FRAME");
  EXPECT_TRUE(wrong_kind.closed_by_peer());

  Client oversized(daemon.port());
  std::vector<std::byte> header(net::kFrameHeaderLen);
  header[0] = std::byte{0xFF};
  header[1] = std::byte{0xFF};
  header[2] = std::byte{0xFF};
  header[3] = std::byte{0xFF};
  header[4] = std::byte{net::kProtocolVersion};
  header[5] = std::byte{net::kKindRequest};
  oversized.send_raw(header);
  ASSERT_TRUE(oversized.recv(reply));
  EXPECT_EQ(status_of(reply.json), "FRAME_TOO_LARGE");
  EXPECT_TRUE(oversized.closed_by_peer());

  EXPECT_EQ(status_of(net::wire_error(make_status(Code::kIoError), true)), "OUTCOME_UNKNOWN");
  EXPECT_EQ(status_of(net::wire_error(make_status(Code::kIoError), false)), "UNAVAILABLE");
  EXPECT_EQ(status_of(net::wire_error(make_status(Code::kCorruption), true)), "UNAVAILABLE");
  EXPECT_EQ(status_of(net::wire_error(make_status(Code::kBusy))), "BUSY");
}

TEST(INV_7, NoSecretsInErrors) {
  Daemon daemon;
  Client client(daemon.port());
  ASSERT_EQ(status_of(client.auth("acme", "test-secret")), "OK");
  const std::string session = "very-private-session-name";
  const std::string payload = "very-private-payload-bytes";
  ASSERT_EQ(status_of(client.call(create(session, 1))), "OK");
  std::vector<std::string> responses = {
      client.call(create(session, 2)),
      client.call(get("absent-" + session)),
      client.call(commit(session, 9, 3, payload)),
      client.call(commit(session, 1, 4, payload, std::string(300, 'k'))),
      client.call(R"({"op":"GET","session_id":"x","token":"test-secret"})"),
      client.call(R"({"op":"CREATE","session_id":")" + session +
                  R"(","expected_version":"0","operation_id":"test-secret"})"),
  };
  Client bad(daemon.port());
  responses.push_back(bad.auth("acme", "wrong-token-value"));
  for (const auto& response : responses) {
    EXPECT_NE(status_of(response), "OK") << response;
    for (const auto& secret : {std::string("test-secret"), std::string("other-secret"),
                               std::string("wrong-token-value"), session, payload, b64(payload),
                               daemon.dir()}) {
      EXPECT_EQ(response.find(secret), std::string::npos) << response;
    }
  }
}

}
}
