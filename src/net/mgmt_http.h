// mgmt_http: asynchronous management endpoints
#pragma once

#include <asio.hpp>
#include <functional>

#include "vesta/metrics/metrics.h"

namespace vesta::net {

[[nodiscard]] asio::ip::tcp::acceptor make_management_listener(asio::io_context& io,
                                                               asio::ip::tcp::endpoint endpoint = {
                                                                   asio::ip::address_v4::loopback(),
                                                                   9100});

[[nodiscard]] asio::awaitable<void> serve_management(asio::ip::tcp::acceptor& listener,
                                                     const metrics::Registry& registry,
                                                     std::function<bool()> ready);

}
