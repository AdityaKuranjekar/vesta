// config: daemon settings loaded from key-value files
#pragma once

#include <asio/ip/tcp.hpp>

#include "vesta/net/server.h"

namespace vesta::daemon {

struct Settings {
  net::Config network;
  storage::Options storage;
  cache::CacheConfig cache;
  asio::ip::tcp::endpoint management{asio::ip::make_address("127.0.0.1"), 9100};
};

Settings load_config(const char* path);

}
