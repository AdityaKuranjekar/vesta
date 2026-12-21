// metrics_test: Prometheus observations and management HTTP integration
#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <thread>

#include "net/mgmt_http.h"

namespace {

using asio::ip::tcp;

std::string request(const tcp::endpoint& endpoint, std::string_view headers) {
  asio::io_context client;
  tcp::socket socket(client);
  socket.connect(endpoint);
  asio::write(socket, asio::buffer(headers));

  std::string response;
  std::array<char, 4096> input{};
  asio::error_code error;
  while (!error) {
    const auto size = socket.read_some(asio::buffer(input), error);
    response.append(input.data(), size);
  }
  EXPECT_EQ(error, asio::error::eof);
  return response;
}

TEST(IT_METRICS, CountersMove) {
  vesta::metrics::Registry registry;
  auto& wasted = registry.counter("vesta_prefetch_wasted_bytes_total");
  {
    std::jthread first([&] { wasted.inc(12); });
    std::jthread second([&] { wasted.inc(8); });
  }
  registry.gauge("vesta_queue_depth").add(2);
  registry.gauge("vesta_queue_bytes").set(128);
  registry.gauge("vesta_cache_bytes{tenant=\"acme\",kind=\"reserved\"}").set(4096);
  registry.gauge("vesta_cache_bytes{tenant=\"acme\",kind=\"occupied\"}").set(256);
  registry.gauge("vesta_write_path_open").set(1);
  auto& latency = registry.histogram("vesta_commit_latency_seconds");
  latency.observe(1);
  latency.observe(3);
  latency.observe(10'000'000);
  latency.observe(10'000'001);
  registry.histogram("vesta_fsync_batch_records").observe(4);

  const auto rendered = registry.render_prometheus();
  for (const auto* line : {
           "# TYPE vesta_prefetch_wasted_bytes_total counter\n",
           "vesta_prefetch_wasted_bytes_total 20\n",
           "vesta_queue_depth 2\n",
           "vesta_queue_bytes 128\n",
           "vesta_cache_bytes{tenant=\"acme\",kind=\"reserved\"} 4096\n",
           "vesta_cache_bytes{tenant=\"acme\",kind=\"occupied\"} 256\n",
           "vesta_write_path_open 1\n",
           "vesta_commit_latency_seconds_bucket{le=\"0.000001\"} 1\n",
           "vesta_commit_latency_seconds_bucket{le=\"0.000002\"} 1\n",
           "vesta_commit_latency_seconds_bucket{le=\"0.000004\"} 2\n",
           "vesta_commit_latency_seconds_bucket{le=\"10\"} 3\n",
           "vesta_commit_latency_seconds_bucket{le=\"+Inf\"} 4\n",
           "vesta_commit_latency_seconds_sum 20.000005\n",
           "vesta_commit_latency_seconds_count 4\n",
           "vesta_fsync_batch_records_bucket{le=\"4\"} 1\n",
           "vesta_fsync_batch_records_sum 4\n",
           "vesta_recovery_seconds_count 0\n",
           "vesta_resume_stall_seconds_count 0\n",
       }) {
    EXPECT_NE(rendered.find(line), std::string::npos) << line;
  }
}

TEST(IT_METRICS, ManagementHttp) {
  vesta::metrics::Registry registry;
  std::atomic<bool> ready{true};
  asio::io_context io;
  auto listener = vesta::net::make_management_listener(io, {asio::ip::address_v4::loopback(), 0});
  const auto endpoint = listener.local_endpoint();
  asio::co_spawn(io, vesta::net::serve_management(listener, registry, [&] { return ready.load(); }),
                 asio::detached);
  std::jthread server([&](std::stop_token stop) {
    const std::stop_callback shutdown(stop, [&] { io.stop(); });
    io.run();
  });

  const auto metrics = request(endpoint, "GET /metrics HTTP/1.0\r\n\r\n");
  const auto body = registry.render_prometheus();
  EXPECT_TRUE(metrics.starts_with("HTTP/1.0 200 OK\r\n"));
  EXPECT_NE(metrics.find("Content-Type: text/plain; version=0.0.4"), std::string::npos);
  EXPECT_NE(metrics.find("Content-Length: " + std::to_string(body.size()) + "\r\n"),
            std::string::npos);
  EXPECT_TRUE(metrics.ends_with("\r\n\r\n" + body));
  EXPECT_TRUE(request(endpoint, "GET /health HTTP/1.0\r\n\r\n").ends_with("\r\n\r\nok\n"));
  ready.store(false);
  EXPECT_TRUE(request(endpoint, "GET /health HTTP/1.0\r\n\r\n")
                  .starts_with("HTTP/1.0 503 Service Unavailable\r\n"));
  EXPECT_TRUE(
      request(endpoint, "GET /missing HTTP/1.0\r\n\r\n").starts_with("HTTP/1.0 404 Not Found\r\n"));
  EXPECT_TRUE(request(endpoint, "POST /metrics HTTP/1.0\r\n\r\n")
                  .starts_with("HTTP/1.0 405 Method Not Allowed\r\n"));
}

}
