// mgmt_http: asynchronous management endpoints
#pragma once

#include <asio.hpp>
#include <cstdint>
#include <functional>

#include "vesta/metrics/metrics.h"

namespace vesta::net {

inline constexpr uint16_t kManagementPort = 9100;

[[nodiscard]] asio::ip::tcp::acceptor make_management_listener(
    asio::io_context& context,
    const asio::ip::tcp::endpoint& endpoint = {asio::ip::address_v4::loopback(), kManagementPort});

[[nodiscard]] asio::awaitable<void> serve_management(
    std::reference_wrapper<asio::ip::tcp::acceptor> listener,
    std::reference_wrapper<const metrics::Registry> registry, std::function<bool()> ready);

}
