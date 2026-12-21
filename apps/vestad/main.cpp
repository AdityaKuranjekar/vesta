// vestad: open the store and serve client and management requests
#include <asio.hpp>
#include <csignal>
#include <iostream>
#include <thread>

#include "config.h"
#include "net/gateway.h"
#include "net/mgmt_http.h"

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
    vesta::metrics::Registry registry;
    asio::io_context management;
    auto listener = vesta::net::make_management_listener(management, settings.management);
    asio::signal_set signals(management, SIGINT, SIGTERM);
    signals.async_wait([&](asio::error_code ec, int) {
      if (!ec) {
        server.stop();
        management.stop();
      }
    });
    auto ready = [&engine] { return engine.write_path_open(); };
    asio::co_spawn(management, vesta::net::serve_management(listener, registry, ready),
                   [&](std::exception_ptr failure) {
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
