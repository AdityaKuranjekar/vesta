// mgmt_http: bounded HTTP management requests over Asio
#include "net/mgmt_http.h"

#include <chrono>
#include <string>
#include <string_view>

namespace vesta::net {
namespace {

using asio::ip::tcp;
using namespace std::chrono_literals;

asio::awaitable<void> serve_request(tcp::socket connection,
                                    std::reference_wrapper<const metrics::Registry> registry,
                                    std::function<bool()> ready) {
  auto socket = std::make_shared<tcp::socket>(std::move(connection));
  asio::steady_timer deadline(socket->get_executor(), 5s);
  deadline.async_wait([socket](const asio::error_code& error) {
    if (!error) {
      asio::error_code ignored;
      socket->close(ignored);
    }
  });

  std::string request;
  asio::error_code error;
  const auto size =
      co_await asio::async_read_until(*socket, asio::dynamic_buffer(request, 8192), "\r\n\r\n",
                                      asio::redirect_error(asio::use_awaitable, error));
  if (error || size == 0) {
    co_return;
  }
  const auto line = std::string_view(request).substr(0, request.find("\r\n"));
  const auto first_space = line.find(' ');
  const auto last_space = line.rfind(' ');
  std::string_view status = "400 Bad Request";
  std::string_view content_type = "text/plain";
  std::string body = "bad request\n";
  if (first_space != last_space &&
      (line.substr(last_space + 1) == "HTTP/1.0" || line.substr(last_space + 1) == "HTTP/1.1")) {
    const auto method = line.substr(0, first_space);
    const auto path = line.substr(first_space + 1, last_space - first_space - 1);
    if (method != "GET") {
      status = "405 Method Not Allowed";
      body = "method not allowed\n";
    } else if (path == "/metrics") {
      status = "200 OK";
      content_type = "text/plain; version=0.0.4; charset=utf-8";
      body = registry.get().render_prometheus();
    } else if (path == "/health") {
      const bool healthy = ready();
      status = healthy ? "200 OK" : "503 Service Unavailable";
      body = healthy ? "ok\n" : "unavailable\n";
    } else {
      status = "404 Not Found";
      body = "not found\n";
    }
  }

  std::string response = "HTTP/1.0 ";
  response.append(status).append("\r\nContent-Type: ").append(content_type);
  if (status == "405 Method Not Allowed") {
    response.append("\r\nAllow: GET");
  }
  response.append("\r\nConnection: close\r\nContent-Length: ");
  response.append(std::to_string(body.size())).append("\r\n\r\n").append(body);
  co_await asio::async_write(*socket, asio::buffer(response),
                             asio::redirect_error(asio::use_awaitable, error));
}

}

tcp::acceptor make_management_listener(asio::io_context& context, const tcp::endpoint& endpoint) {
  return {context, endpoint};
}

asio::awaitable<void> serve_management(std::reference_wrapper<tcp::acceptor> listener,
                                       std::reference_wrapper<const metrics::Registry> registry,
                                       std::function<bool()> ready) {
  for (;;) {
    const auto executor = asio::make_strand(listener.get().get_executor());
    asio::error_code error;
    auto socket = co_await listener.get().async_accept(
        executor, asio::redirect_error(asio::use_awaitable, error));
    if (error) {
      co_return;
    }
    asio::co_spawn(executor, serve_request(std::move(socket), registry, ready), asio::detached);
  }
}

}
