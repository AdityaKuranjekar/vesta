// limits_test: every configured cap at N and N+1, config consistency, slow consumers and tenant isolation
#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <optional>

#include "support/client.h"

namespace vesta::test {
namespace {

std::string create(const std::string& session, uint64_t op) {
  return R"({"op":"CREATE","session_id":")" + session + R"(","expected_version":"0","operation_id":")" +
         op_id(op) + R"("})";
}

std::string commit_patches(const std::string& session, uint64_t expected, uint64_t op,
                           const std::string& patches, const std::string& extra = "") {
  return R"({"op":"COMMIT","session_id":")" + session + R"(","expected_version":")" +
         std::to_string(expected) + R"(","operation_id":")" + op_id(op) + R"(","patches":[)" +
         patches + "]" + extra + "}";
}

std::string set_patch(const std::string& key, const std::string& value) {
  return R"({"kind":"set","key":")" + key + R"(","value":")" + b64(value) + R"("})";
}

std::string patch_list(size_t count) {
  std::string out;
  for (size_t i = 0; i < count; ++i) {
    if (i) out += ',';
    out += set_patch("k" + std::to_string(i), "v");
  }
  return out;
}

Client authed(Daemon& daemon, const std::string& tenant = "acme",
              const std::string& token = "test-secret") {
  Client client(daemon.port());
  EXPECT_EQ(status_of(client.auth(tenant, token)), "OK");
  return client;
}

DaemonOptions small_limits() {
  auto options = default_daemon_options();
  auto& l = options.config.limits;
  l.max_id_bytes = 16;
  l.max_key_bytes = 8;
  l.max_patches = 4;
  l.max_checkpoints = 2;
  l.max_item_bytes = 64;
  l.max_session_bytes = 256;
  l.blob_inline_threshold = 64;
  l.blob_chunk_bytes = 32;
  l.max_get_bytes = 4096;
  options.config.wire.max_frame_bytes = 2048;
  options.config.wire.max_response_bytes = 4096;
  options.config.wire.max_connections = 4;
  options.config.json.max_total_bytes = 4096;
  options.config.json.max_string_bytes = 2048;
  options.config.wire.outbound_bytes_cap = 1U << 20;
  options.config.wire.queue_max_bytes = 1U << 20;
  options.config.wire.queue_max_items = 64;
  sync_limits(options);
  return options;
}

TEST(INV_7, EveryLimitAtAndAbove) {
  auto options = small_limits();
  ASSERT_TRUE(net::validate_config(options.config, options.storage).ok());
  Daemon daemon(options);
  auto client = authed(daemon);
  uint64_t op = 1;

  const std::string id_ok(16, 'a');
  EXPECT_EQ(status_of(client.call(create(id_ok, op++))), "OK");
  EXPECT_EQ(status_of(client.call(create(std::string(17, 'b'), op++))), "LIMIT_EXCEEDED");

  EXPECT_EQ(status_of(client.call(commit_patches(id_ok, 1, op++, set_patch(std::string(8, 'k'), "v")))),
            "OK");
  EXPECT_EQ(
      status_of(client.call(commit_patches(id_ok, 2, op++, set_patch(std::string(9, 'k'), "v")))),
      "LIMIT_EXCEEDED");

  ASSERT_EQ(status_of(client.call(create("p", op++))), "OK");
  EXPECT_EQ(status_of(client.call(commit_patches("p", 1, op++, patch_list(4)))), "OK");
  EXPECT_EQ(status_of(client.call(commit_patches("p", 2, op++, patch_list(5)))), "LIMIT_EXCEEDED");

  ASSERT_EQ(status_of(client.call(create("i", op++))), "OK");
  EXPECT_EQ(status_of(client.call(commit_patches("i", 1, op++, set_patch("a", std::string(64, 'x'))))),
            "OK");
  EXPECT_EQ(status_of(client.call(commit_patches("i", 2, op++, set_patch("b", std::string(65, 'x'))))),
            "LIMIT_EXCEEDED");

  ASSERT_EQ(status_of(client.call(create("big", op++))), "OK");
  std::string four;
  for (int i = 0; i < 4; ++i) {
    if (i) four += ',';
    four += set_patch("s" + std::to_string(i), std::string(62, 'y'));
  }
  EXPECT_EQ(status_of(client.call(commit_patches("big", 1, op++, four))), "OK");
  EXPECT_EQ(status_of(client.call(commit_patches("big", 2, op++, set_patch("s9", "z")))),
            "LIMIT_EXCEEDED");

  ASSERT_EQ(status_of(client.call(create("c", op++))), "OK");
  uint64_t cv = 1;
  for (const char* name : {"c1", "c2"}) {
    const auto extra = std::string(R"(,"checkpoint":{"action":"bind","name":")") + name + R"("})";
    EXPECT_EQ(status_of(client.call(commit_patches("c", cv++, op++, set_patch("a", "v"), extra))),
              "OK");
  }
  EXPECT_EQ(status_of(client.call(commit_patches("c", cv, op++, set_patch("a", "v"),
                                                 R"(,"checkpoint":{"action":"bind","name":"c3"})"))),
            "LIMIT_EXCEEDED");

  EXPECT_EQ(status_of(client.call(
                R"({"op":"GET_BLOB","session_id":"i","version":"2","key":"a","item_index":"0","offset":"0","length":"33"})")),
            "LIMIT_EXCEEDED");

  const auto frame_with_body = [](size_t body) {
    const std::string prefix = R"({"op":"GET","session_id":")";
    const std::string suffix = R"("})";
    return prefix + std::string(body - prefix.size() - suffix.size(), 'q') + suffix;
  };
  {
    auto at = authed(daemon);
    EXPECT_EQ(status_of(at.call(frame_with_body(2048))), "NOT_FOUND");
  }
  {
    auto above = authed(daemon);
    above.send(frame_with_body(2049));
    net::Frame reply;
    ASSERT_TRUE(above.recv(reply));
    EXPECT_EQ(status_of(reply.json), "FRAME_TOO_LARGE");
    EXPECT_TRUE(above.closed_by_peer());
  }

  {
    auto capped = small_limits();
    capped.config.wire.max_connections = 2;
    Daemon capped_daemon(capped);
    auto a = authed(capped_daemon);
    auto b = authed(capped_daemon);
    Client c(capped_daemon.port());
    EXPECT_TRUE(c.closed_by_peer());
    EXPECT_EQ(status_of(a.call(R"({"op":"HEALTH"})")), "OK");
    EXPECT_EQ(status_of(b.call(R"({"op":"HEALTH"})")), "OK");
  }
}

TEST(INV_7, InconsistentConfig) {
  const auto base = default_daemon_options();
  ASSERT_TRUE(net::validate_config(base.config, base.storage).ok());

  using Mutate = std::function<void(DaemonOptions&)>;
  const std::vector<std::pair<const char*, Mutate>> cases = {
      {"zero io threads", [](DaemonOptions& o) { o.config.io_threads = 0; }},
      {"zero max_id_bytes", [](DaemonOptions& o) { o.config.limits.max_id_bytes = 0; }},
      {"zero request timeout", [](DaemonOptions& o) { o.config.wire.request_timeout_ms = 0; }},
      {"empty listen address", [](DaemonOptions& o) { o.config.listen_address.clear(); }},
      {"threshold above item cap",
       [](DaemonOptions& o) { o.config.limits.blob_inline_threshold = (1ULL << 20) + 1; }},
      {"item above session cap",
       [](DaemonOptions& o) { o.config.limits.max_item_bytes = (16ULL << 20) + 1; }},
      {"chunk above item cap", [](DaemonOptions& o) { o.config.limits.blob_chunk_bytes = (1U << 20) + 1; }},
      {"get above response cap", [](DaemonOptions& o) { o.config.limits.max_get_bytes = (8ULL << 20) + 1; }},
      {"frame above queue bytes",
       [](DaemonOptions& o) { o.config.wire.queue_max_bytes = o.config.wire.max_frame_bytes; }},
      {"frame above json total", [](DaemonOptions& o) { o.config.json.max_total_bytes = 1024; }},
      {"queue timeout above request timeout",
       [](DaemonOptions& o) { o.config.wire.queue_timeout_ms = o.config.wire.request_timeout_ms + 1; }},
      {"outbound below response",
       [](DaemonOptions& o) { o.config.wire.outbound_bytes_cap = o.config.wire.max_response_bytes; }},
      {"storage K zero", [](DaemonOptions& o) { o.storage.K = 0; }},
      {"storage limits differ", [](DaemonOptions& o) { o.storage.limits.max_patches += 1; }},
      {"retry horizon differs", [](DaemonOptions& o) { o.storage.retry_horizon_R += 1; }},
      {"queue items differ", [](DaemonOptions& o) { o.storage.queue_max_items += 1; }},
      {"record above segment",
       [](DaemonOptions& o) { o.storage.segment_max_bytes = o.config.limits.max_record_bytes; }},
      {"empty tenant", [](DaemonOptions& o) { o.config.tenant_tokens[""] = "t"; }},
      {"empty token", [](DaemonOptions& o) { o.config.tenant_tokens["x"] = ""; }},
  };
  for (const auto& [name, mutate] : cases) {
    auto options = base;
    mutate(options);
    EXPECT_EQ(net::validate_config(options.config, options.storage).code, Code::kInvalidArgument)
        << name;
  }
}

TEST(INV_7, SlowConsumer) {
  auto options = default_daemon_options();
  options.config.limits.max_item_bytes = 1ULL << 20;
  options.config.limits.blob_inline_threshold = 1ULL << 20;
  options.config.wire.max_connections = 2;
  options.config.wire.request_timeout_ms = 5000;
  options.config.wire.queue_timeout_ms = 1500;
  sync_limits(options);
  ASSERT_TRUE(net::validate_config(options.config, options.storage).ok());
  Daemon daemon(options);
  auto writer = authed(daemon);
  ASSERT_EQ(status_of(writer.call(create("fat", 1))), "OK");
  for (int i = 0; i < 3; ++i) {
    const auto value = std::string(700U << 10, static_cast<char>('a' + i));
    const auto patch = set_patch("k" + std::to_string(i), value);
    ASSERT_EQ(status_of(writer.call(commit_patches("fat", 1 + i, 2 + i, patch))), "OK");
  }

  Client slow(daemon.port(), 4096);
  ASSERT_EQ(status_of(slow.auth("acme", "test-secret")), "OK");
  slow.send(R"({"op":"GET","session_id":"fat"})");
  using namespace std::chrono_literals;
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  std::optional<Client> healthy;
  do {
    healthy.emplace(daemon.port());
    if (status_of(healthy->auth("acme", "test-secret")) == "OK") break;
    healthy.reset();
    Client::idle(50);
  } while (std::chrono::steady_clock::now() < deadline);
  ASSERT_TRUE(healthy.has_value()) << "Slow consumer did not release its connection slot";

  const auto received = slow.drain_to_close(3000);
  ASSERT_TRUE(received.has_value()) << "Slow consumer socket did not close";
  EXPECT_GT(*received, 0U);
  EXPECT_LT(*received, 2U << 20);

  EXPECT_EQ(status_of(healthy->call(R"({"op":"HEALTH"})")), "OK");
  healthy->send_raw(std::vector<std::byte>(3, std::byte{0}));
  EXPECT_TRUE(healthy->closed_by_peer(8000));
}

TEST(INV_12, BadToken) {
  Daemon daemon;
  const std::vector<std::pair<std::string, std::string>> attempts = {
      {"acme", "wrong"},          {"acme", "test-secre"},    {"acme", "test-secret!"},
      {"acme", "other-secret"},   {"acme", ""},              {"nobody", "test-secret"},
      {"", "test-secret"},        {"ACME", "test-secret"},
  };
  for (const auto& [tenant, token] : attempts) {
    Client client(daemon.port());
    const auto reply = client.auth(tenant, token);
    EXPECT_EQ(status_of(reply), "UNAUTHENTICATED") << tenant << "/" << token;
    EXPECT_TRUE(client.closed_by_peer());
  }
  Client not_auth_first(daemon.port());
  EXPECT_EQ(status_of(not_auth_first.call(R"({"op":"STATS"})")), "UNAUTHENTICATED");
  EXPECT_TRUE(not_auth_first.closed_by_peer());

  Client good(daemon.port());
  EXPECT_EQ(status_of(good.auth("acme", "test-secret")), "OK");
}

TEST(INV_12, CrossTenant) {
  Daemon daemon;
  auto acme = authed(daemon, "acme", "test-secret");
  auto globex = authed(daemon, "globex", "other-secret");
  ASSERT_EQ(status_of(acme.call(create("shared", 1))), "OK");
  ASSERT_EQ(status_of(acme.call(commit_patches("shared", 1, 2, set_patch("k", "acme-bytes")))),
            "OK");

  EXPECT_EQ(status_of(globex.call(R"({"op":"GET","session_id":"shared"})")), "NOT_FOUND");
  EXPECT_EQ(status_of(globex.call(
                R"({"op":"DELETE","session_id":"shared","expected_version":"2","operation_id":")" +
                op_id(77) + R"("})")),
            "NOT_FOUND");
  EXPECT_EQ(field_of(globex.call(R"({"op":"STATS"})"), "sessions"), "0");

  ASSERT_EQ(status_of(globex.call(create("shared", 1))), "OK");
  auto theirs = globex.call(commit_patches("shared", 1, 2, set_patch("k", "globex-bytes")));
  ASSERT_EQ(status_of(theirs), "OK");
  EXPECT_EQ(field_of(theirs, "version"), "2");

  auto mine = acme.call(R"({"op":"GET","session_id":"shared"})");
  EXPECT_NE(mine.find(b64("acme-bytes")), std::string::npos);
  EXPECT_EQ(mine.find(b64("globex-bytes")), std::string::npos);
  auto other = globex.call(R"({"op":"GET","session_id":"shared"})");
  EXPECT_NE(other.find(b64("globex-bytes")), std::string::npos);
  EXPECT_EQ(other.find(b64("acme-bytes")), std::string::npos);

  EXPECT_EQ(field_of(acme.call(R"({"op":"STATS"})"), "sessions"), "1");
  EXPECT_EQ(field_of(globex.call(R"({"op":"STATS"})"), "sessions"), "1");
}

TEST(INV_12, NoSecretsInLogs) {
  testing::internal::CaptureStdout();
  testing::internal::CaptureStderr();
  {
    Daemon daemon;
    auto client = authed(daemon);
    const std::string session = "private-session-id";
    const std::string payload = "private-payload-bytes";
    (void)client.call(create(session, 1));
    (void)client.call(commit_patches(session, 1, 2, set_patch("k", payload)));
    (void)client.call(R"({"op":"GET","session_id":"private-session-id"})");
    (void)client.call(commit_patches(session, 9, 3, set_patch("k", payload)));
    Client bad(daemon.port());
    (void)bad.auth("acme", "wrong-token-value");
    Client malformed(daemon.port());
    malformed.send_raw(std::vector<std::byte>(net::kFrameHeaderLen, std::byte{0xEE}));
    (void)malformed.closed_by_peer();
  }
  const auto out = testing::internal::GetCapturedStdout() + testing::internal::GetCapturedStderr();
  for (const auto& secret : {"test-secret", "other-secret", "wrong-token-value",
                             "private-session-id", "private-payload-bytes"}) {
    EXPECT_EQ(out.find(secret), std::string::npos) << secret;
  }
}

}
}
