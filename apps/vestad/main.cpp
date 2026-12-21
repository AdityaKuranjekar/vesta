// vestad: open the store and serve client and management requests
#include <asio.hpp>
#include <csignal>
#include <iostream>
#include <thread>

#include "config.h"
#include "net/gateway.h"

namespace {

using asio::ip::tcp;

asio::awaitable<void> manage(tcp::acceptor& listener, vesta::storage::Engine& engine) {
  for (;;) {
    auto socket =
        std::make_shared<tcp::socket>(co_await listener.async_accept(asio::use_awaitable));
    asio::steady_timer deadline(socket->get_executor(), std::chrono::seconds(2));
    deadline.async_wait([socket](asio::error_code ec) {
      if (!ec) {
        asio::error_code ignored;
        socket->close(ignored);
      }
    });
    asio::error_code ec;
    std::string request;
    co_await asio::async_read_until(*socket, asio::dynamic_buffer(request, 4096), "\r\n\r\n",
                                    asio::redirect_error(asio::use_awaitable, ec));
    if (ec) {
      socket->close(ec);
      continue;
    }

    std::string response;
    if (request.starts_with("GET /health HTTP/") || request.starts_with("GET /ready HTTP/")) {
      response = engine.write_path_open() ? "HTTP/1.1 200 OK" : "HTTP/1.1 503 Service Unavailable";
    } else {
      response = "HTTP/1.1 404 Not Found";
    }
    response += "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    co_await asio::async_write(*socket, asio::buffer(response),
                               asio::redirect_error(asio::use_awaitable, ec));
    socket->close(ec);
  }
}

}

int main(int argc, char** argv) {
  if (argc != 1 && (argc != 3 || std::string_view(argv[1]) != "--config")) {
    std::cerr << "Usage: vestad [--config vestad.conf]\n";
    return 2;
  }
  try {
    auto settings = vesta::daemon::load_config(argc == 1 ? "vestad.conf" : argv[2]);
    vesta::RealClock clock;
    settings.storage.clock = &clock;
    auto fs = vesta::fs::make_posix_fs();
    auto opened = vesta::storage::Engine::open(*fs, settings.storage);
    if (!opened) {
      std::cerr << "vestad: storage startup failed (" << vesta::code_name(opened.error().code)
                << ")\n";
      return 1;
    }
    auto& engine = **opened;
    auto dispatch = vesta::net::engine_dispatch(engine, nullptr, settings.network);
    vesta::net::Gateway server(std::move(settings.network), std::move(dispatch), clock);
    asio::io_context management;
    tcp::acceptor listener(management, settings.management);
    asio::signal_set signals(management, SIGINT, SIGTERM);
    signals.async_wait([&](asio::error_code ec, int) {
      if (!ec) {
        server.stop();
        management.stop();
      }
    });
    asio::co_spawn(management, manage(listener, engine), [&](std::exception_ptr failure) {
      if (failure) {
        std::cerr << "vestad: management listener failed\n";
        server.stop();
        management.stop();
      }
    });
    std::jthread manager([&] { management.run(); });
    try {
      server.run();
    } catch (...) {
      management.stop();
      throw;
    }
    management.stop();
    manager.join();
  } catch (const std::exception& error) {
    std::cerr << "vestad: " << error.what() << '\n';
    return 1;
  }
  return 0;
}
