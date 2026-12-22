// client: framed TCP test client and in-process vestad harness
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "net/gateway.h"
#include "vesta/cache/cache.h"
#include "vesta/fs/fs.h"
#include "vesta/net/frame.h"
#include "vesta/storage/engine.h"

namespace vesta::test {

class Client {
 public:
  explicit Client(uint16_t port, int receive_buffer = 0);
  ~Client();
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;
  Client(Client&& other) noexcept : fd_(other.fd_), next_id_(other.next_id_) { other.fd_ = -1; }

  void send(std::string json);
  void send_raw(const std::vector<std::byte>& bytes);
  bool recv(net::Frame& out, int timeout_ms = 5000);
  std::string call(std::string json);
  std::string auth(const std::string& tenant, const std::string& token);
  bool closed_by_peer(int timeout_ms = 3000);
  std::optional<size_t> drain_to_close(int timeout_ms);
  static void idle(int ms);
  uint64_t last_id() const { return next_id_ - 1; }

 private:
  bool read_exact(std::byte* out, size_t size, int timeout_ms);

  int fd_ = -1;
  uint64_t next_id_ = 1;
};

std::string status_of(const std::string& json);
std::string field_of(const std::string& json, const std::string& name);
std::string op_id(uint64_t n);
std::string b64(const std::string& raw);

struct DaemonOptions {
  net::Config config;
  storage::Options storage;
};

DaemonOptions default_daemon_options();
void sync_limits(DaemonOptions& options);

class Daemon {
 public:
  explicit Daemon(DaemonOptions options = default_daemon_options());
  ~Daemon();
  Daemon(const Daemon&) = delete;
  Daemon& operator=(const Daemon&) = delete;

  uint16_t port() const;
  const std::string& dir() const { return dir_; }
  storage::Engine& engine() { return *engine_; }

 private:
  std::string dir_;
  RealClock clock_;
  std::unique_ptr<fs::Fs> fs_;
  std::unique_ptr<storage::Engine> engine_;
  std::unique_ptr<cache::Cache> cache_;
  std::unique_ptr<net::Server> server_;
  std::jthread runner_;
};

}
