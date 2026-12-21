// server: stub until T103
#include "vesta/net/server.h"

namespace vesta::net {

struct Server::Impl {};

Status validate_config(const Config&, const storage::Options&) { unimplemented("validate_config"); }
Server::Server(storage::Engine&, cache::Cache&, Config, Clock&) : impl_(std::make_unique<Impl>()) {
  unimplemented("Server");
}
Server::~Server() = default;
void Server::run() { unimplemented("Server::run"); }
void Server::stop() { unimplemented("Server::stop"); }
uint16_t Server::bound_port() const { unimplemented("Server::bound_port"); }

}  // namespace vesta::net
