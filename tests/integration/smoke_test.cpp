// smoke_test: exercise AUTH and HEALTH through the TCP gateway
#include <gtest/gtest.h>

#include <asio.hpp>
#include <thread>

#include "net/gateway.h"
#include "vesta/net/frame.h"

namespace {

using asio::ip::tcp;
using namespace vesta::net;

Frame exchange(tcp::socket& socket, uint64_t id, std::string json) {
  const auto request = encode_frame({kProtocolVersion, kKindRequest, id, std::move(json)});
  asio::write(socket, asio::buffer(request));
  std::vector<std::byte> response(kFrameHeaderLen);
  asio::read(socket, asio::buffer(response));
  uint32_t size = 0;
  for (size_t i = 0; i < 4; ++i) size = (size << 8U) | std::to_integer<uint8_t>(response[i]);
  if (size > 4096) throw std::runtime_error("oversized smoke reply");
  response.resize(kFrameHeaderLen + size);
  asio::read(socket, asio::buffer(response.data() + kFrameHeaderLen, size));
  auto [status, frame] = parse_frame(response, 4096, nullptr);
  EXPECT_EQ(status, FrameStatus::kOk);
  EXPECT_EQ(frame.kind, kKindResponse);
  EXPECT_EQ(frame.request_id, id);
  return frame;
}

}

TEST(IT_SMOKE, AuthAndHealth) {
  Config config;
  config.port = 0;
  config.tenant_tokens.emplace("acme", "test-secret");
  vesta::RealClock clock;
  Gateway gateway(
      std::move(config),
      [](Op op, const JsonValue&, const std::string& tenant, std::string_view, Reply reply) {
        reply(encode_health(op == Op::kHealth && tenant == "acme"));
      },
      clock);
  const auto endpoint = tcp::endpoint(asio::ip::address_v4::loopback(), gateway.bound_port());
  std::jthread runner([&](std::stop_token stop) {
    std::stop_callback cleanup(stop, [&] { gateway.stop(); });
    gateway.run();
  });
  asio::io_context io;
  tcp::socket client(io);
  client.connect(endpoint);
  auto auth = exchange(client, 7, R"({"op":"AUTH","tenant_id":"acme","token":"test-secret"})");
  auto payload = parse_strict(auth.json, {});
  ASSERT_TRUE(payload.has_value());
  ASSERT_NE(payload->get("status"), nullptr);
  EXPECT_EQ(payload->get("status")->as_string(), "OK");
  ASSERT_NE(payload->get("result"), nullptr);
  EXPECT_NE(payload->get("result")->get("limits"), nullptr);
  EXPECT_EQ(exchange(client, 8, R"({"op":"HEALTH"})").json, encode_health(true));

  EXPECT_EQ(exchange(client, 9, R"({"op":"AUTH","tenant_id":"acme","token":"test-secret"})").json,
            wire_error(vesta::make_status(vesta::Code::kUnauthenticated)));
  std::array<char, 1> byte{};
  asio::error_code ec;
  client.read_some(asio::buffer(byte), ec);
  EXPECT_EQ(ec, asio::error::eof);

  tcp::socket unauthenticated(io);
  unauthenticated.connect(endpoint);
  EXPECT_EQ(exchange(unauthenticated, 10, R"({"op":"HEALTH"})").json,
            wire_error(vesta::make_status(vesta::Code::kUnauthenticated)));
  unauthenticated.read_some(asio::buffer(byte), ec);
  EXPECT_EQ(ec, asio::error::eof);
}
