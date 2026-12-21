// server: asio gateway enforcing wire limits and tenant binding
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "vesta/cache/cache.h"
#include "vesta/common/clock.h"
#include "vesta/net/json.h"
#include "vesta/session/limits.h"
#include "vesta/storage/engine.h"

namespace vesta::net {

struct WireLimits {
  uint32_t max_frame_bytes = 8U << 20;
  uint32_t max_response_bytes = 8U << 20;
  uint32_t max_connections = 256;
  uint64_t queue_max_items = 4096;
  uint64_t queue_max_bytes = 64ULL << 20;
  uint32_t queue_timeout_ms = 5000;
  uint32_t request_timeout_ms = 10000;
  uint32_t partial_frame_timeout_ms = 5000;
  uint64_t outbound_bytes_cap = 16ULL << 20;
  uint32_t hint_ttl_ms = 300000;
};

struct Config {
  std::string listen_address = "127.0.0.1";
  uint16_t port = 7700;
  uint32_t io_threads = 2;
  std::map<std::string, std::string> tenant_tokens;
  WireLimits wire;
  JsonLimits json;
  session::Limits limits;
  uint32_t retry_horizon_R = 100000;
};

[[nodiscard]] Status validate_config(const Config& config, const storage::Options& options);

class Server {
 public:
  Server(storage::Engine& engine, cache::Cache& cache, Config config, Clock& clock);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  void run();
  void stop();
  [[nodiscard]] uint16_t bound_port() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace vesta::net
