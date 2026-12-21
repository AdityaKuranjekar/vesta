// gateway: internal TCP transport and request handoff
#pragma once

#include <functional>

#include "vesta/net/schema.h"
#include "vesta/net/server.h"

namespace vesta::net {

using Reply = std::function<void(std::string)>;
using Dispatch =
    std::function<void(Op, const JsonValue&, const std::string&, std::string_view, Reply)>;

std::string wire_error(Status status, bool admitted = false);
bool authenticate(const Config& config, const JsonValue& request);
std::string encode_auth(const Config& config);
std::string dispatch_blob(storage::Engine& engine, cache::Cache* cache,
                          const session::Limits& limits, const JsonValue& request,
                          const std::string& tenant);
void dispatch_hint(storage::Engine& engine, cache::Cache& cache, const std::string& tenant,
                   const std::string& session_id, uint64_t version, uint32_t ttl_ms);
Dispatch engine_dispatch(storage::Engine& engine, cache::Cache* cache, const Config& config);

class Gateway {
 public:
  Gateway(Config config, Dispatch dispatch, Clock& clock);
  ~Gateway();
  Gateway(const Gateway&) = delete;
  Gateway& operator=(const Gateway&) = delete;
  Gateway(Gateway&&) = delete;
  Gateway& operator=(Gateway&&) = delete;
  void run();
  void stop();
  [[nodiscard]] uint16_t bound_port() const;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

}
