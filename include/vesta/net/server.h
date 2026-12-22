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

inline constexpr uint32_t kDefaultWireMaxFrameBytes = 8U << 20;
inline constexpr uint32_t kDefaultWireMaxResponseBytes = 8U << 20;
inline constexpr uint32_t kDefaultWireMaxConnections = 256;
inline constexpr uint64_t kDefaultWireQueueMaxItems = 4096;
inline constexpr uint64_t kDefaultWireQueueMaxBytes = 64ULL << 20;
inline constexpr uint32_t kDefaultWireQueueTimeoutMs = 5000;
inline constexpr uint32_t kDefaultWireRequestTimeoutMs = 10000;
inline constexpr uint32_t kDefaultWirePartialFrameTimeoutMs = 5000;
inline constexpr uint64_t kDefaultWireOutboundBytesCap = 16ULL << 20;
inline constexpr uint32_t kDefaultWireHintTtlMs = 300000;
inline constexpr uint16_t kDefaultWirePort = 7700;
inline constexpr uint32_t kDefaultWireRetryHorizonR = 100000;

struct WireLimits {
  uint32_t max_frame_bytes = kDefaultWireMaxFrameBytes;
  uint32_t max_response_bytes = kDefaultWireMaxResponseBytes;
  uint32_t max_connections = kDefaultWireMaxConnections;
  uint64_t queue_max_items = kDefaultWireQueueMaxItems;
  uint64_t queue_max_bytes = kDefaultWireQueueMaxBytes;
  uint32_t queue_timeout_ms = kDefaultWireQueueTimeoutMs;
  uint32_t request_timeout_ms = kDefaultWireRequestTimeoutMs;
  uint32_t partial_frame_timeout_ms = kDefaultWirePartialFrameTimeoutMs;
  uint64_t outbound_bytes_cap = kDefaultWireOutboundBytesCap;
  uint32_t hint_ttl_ms = kDefaultWireHintTtlMs;
};

struct Config {
  std::string listen_address = "127.0.0.1";
  uint16_t port = kDefaultWirePort;
  uint32_t io_threads = 2;
  std::map<std::string, std::string> tenant_tokens;
  WireLimits wire;
  JsonLimits json;
  session::Limits limits;
  uint32_t retry_horizon_R = kDefaultWireRetryHorizonR;
};

[[nodiscard]] Status validate_config(const Config& config, const storage::Options& options);

class Server {
 public:
  Server(storage::Engine& engine, cache::Cache& cache, Config config, Clock& clock);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  Server(Server&&) = delete;
  Server& operator=(Server&&) = delete;

  void run();
  void stop();
  [[nodiscard]] uint16_t bound_port() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace vesta::net
