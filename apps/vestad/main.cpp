// vestad: open the store and serve client and management requests
#include <asio.hpp>
#include <csignal>
#include <iostream>
#include <string_view>
#include <thread>

#include "config.h"
#include "net/gateway.h"
#include "net/mgmt_http.h"
#include "storage/manifest.h"

int main(int argc, char** argv) {
  bool init = false;
  const char* config = nullptr;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--init" && !init) {
      init = true;
    } else if (arg == "--config" && !config && i + 1 < argc) {
      config = argv[++i];
    } else {
      std::cerr << "Usage: vestad [--init] [--config vestad.conf]\n";
      return 2;
    }
  }
  const auto report = [](std::string_view action, const vesta::Status& error) {
    std::cerr << "vestad: " << action << " failed: " << vesta::code_name(error.code);
    if (!error.msg.empty()) std::cerr << ' ' << error.msg;
    std::cerr << '\n';
    return 1;
  };
  try {
    auto settings = vesta::daemon::load_config(config ? config : "vestad.conf");
    auto fs = vesta::fs::make_posix_fs();
    if (init) {
      auto uuid = vesta::fs::random_uuid();
      if (!uuid) return report("UUID generation", uuid.error());
      const auto& options = settings.storage;
      const vesta::storage::ManifestSettings replay{
          options.K, options.retry_horizon_R, options.segment_max_bytes,
          options.limits.max_record_bytes, options.blob_inline_threshold};
      const auto status = vesta::storage::format_store(*fs, options.dir, *uuid, replay);
      return status.ok() ? 0 : report("store initialization", status);
    }
    vesta::RealClock clock;
    settings.storage.clock = &clock;
    const vesta::cache::RetentionParams retention{.hint_ttl_ms = settings.network.wire.hint_ttl_ms};
    vesta::cache::Cache cache(
        std::move(settings.cache), [retention] { return vesta::cache::make_retention(retention); },
        {}, {}, clock);
    vesta::metrics::Registry registry;
    settings.storage.metrics = &registry;
    auto opened = vesta::storage::Engine::open(*fs, settings.storage);
    if (!opened) return report("storage startup", opened.error());
    auto& engine = **opened;
    auto dispatch = vesta::net::engine_dispatch(engine, &cache, settings.network);
    vesta::net::Gateway server(std::move(settings.network), std::move(dispatch), clock);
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
