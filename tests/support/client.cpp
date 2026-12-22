// client: framed TCP test client and in-process vestad harness
#include "support/client.h"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>

#include "vesta/net/json.h"
#include "vesta/storage/manifest.h"

namespace vesta::test {

Client::Client(uint16_t port, int receive_buffer) {
  fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
  if (receive_buffer > 0) {
    EXPECT_EQ(::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &receive_buffer, sizeof(receive_buffer)), 0);
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

Client::~Client() {
  if (fd_ >= 0) ::close(fd_);
}

void Client::send(std::string json) {
  send_raw(net::encode_frame({net::kProtocolVersion, net::kKindRequest, next_id_++, std::move(json)}));
}

void Client::send_raw(const std::vector<std::byte>& bytes) {
  size_t sent = 0;
  while (sent < bytes.size()) {
    const auto n = ::send(fd_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) return;
    sent += static_cast<size_t>(n);
  }
}

bool Client::read_exact(std::byte* out, size_t size, int timeout_ms) {
  size_t got = 0;
  while (got < size) {
    pollfd p{fd_, POLLIN, 0};
    if (::poll(&p, 1, timeout_ms) <= 0) return false;
    const auto n = ::recv(fd_, out + got, size - got, 0);
    if (n <= 0) return false;
    got += static_cast<size_t>(n);
  }
  return true;
}

bool Client::recv(net::Frame& out, int timeout_ms) {
  std::vector<std::byte> buf(net::kFrameHeaderLen);
  if (!read_exact(buf.data(), buf.size(), timeout_ms)) return false;
  uint32_t size = 0;
  for (size_t i = 0; i < 4; ++i) size = (size << 8U) | std::to_integer<uint8_t>(buf[i]);
  buf.resize(net::kFrameHeaderLen + size);
  if (!read_exact(buf.data() + net::kFrameHeaderLen, size, timeout_ms)) return false;
  auto [status, frame] = net::parse_frame(buf, size, nullptr);
  if (status != net::FrameStatus::kOk) return false;
  out = std::move(frame);
  return true;
}

std::string Client::call(std::string json) {
  send(std::move(json));
  net::Frame frame;
  if (!recv(frame)) return {};
  EXPECT_EQ(frame.request_id, last_id());
  return frame.json;
}

std::string Client::auth(const std::string& tenant, const std::string& token) {
  return call(R"({"op":"AUTH","tenant_id":")" + tenant + R"(","token":")" + token + R"("})");
}

bool Client::closed_by_peer(int timeout_ms) {
  std::array<std::byte, 4096> sink{};
  for (;;) {
    pollfd p{fd_, POLLIN, 0};
    if (::poll(&p, 1, timeout_ms) <= 0) return false;
    const auto n = ::recv(fd_, sink.data(), sink.size(), 0);
    if (n <= 0) return true;
  }
}

void Client::idle(int ms) { ::poll(nullptr, 0, ms); }

std::optional<size_t> Client::drain_to_close(int timeout_ms) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + milliseconds(timeout_ms);
  std::array<std::byte, 65536> sink{};
  size_t total = 0;
  for (;;) {
    const auto remaining = ceil<milliseconds>(deadline - steady_clock::now());
    if (remaining.count() <= 0) return std::nullopt;
    pollfd p{fd_, POLLIN, 0};
    const auto ready = ::poll(&p, 1, static_cast<int>(remaining.count()));
    if (ready < 0 && errno == EINTR) continue;
    if (ready <= 0) return std::nullopt;
    const auto n = ::recv(fd_, sink.data(), sink.size(), MSG_DONTWAIT);
    if (n == 0 || (n < 0 && errno == ECONNRESET)) return total;
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
      return std::nullopt;
    }
    total += static_cast<size_t>(n);
  }
}

std::string status_of(const std::string& json) {
  auto parsed = net::parse_strict(json, {});
  if (!parsed || !parsed->get("status")) return "<unparsable>";
  return parsed->get("status")->as_string();
}

std::string field_of(const std::string& json, const std::string& name) {
  auto parsed = net::parse_strict(json, {});
  if (!parsed) return {};
  if (const auto* result = parsed->get("result")) {
    if (const auto* value = result->get(name)) return value->as_string();
  }
  if (const auto* value = parsed->get(name)) return value->as_string();
  return {};
}

std::string op_id(uint64_t n) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out(32, '0');
  for (size_t i = 0; i < 16; ++i) {
    out[31 - i] = kHex[(n >> (4 * i)) & 0xFU];
  }
  return out;
}

std::string b64(const std::string& raw) {
  return net::base64_encode(std::as_bytes(std::span<const char>(raw.data(), raw.size())));
}

DaemonOptions default_daemon_options() {
  DaemonOptions options;
  options.config.port = 0;
  options.config.io_threads = 2;
  options.config.tenant_tokens.emplace("acme", "test-secret");
  options.config.tenant_tokens.emplace("globex", "other-secret");
  options.storage.batch_max_us = 200;
  options.storage.limits = options.config.limits;
  options.storage.retry_horizon_R = options.config.retry_horizon_R;
  options.storage.queue_max_items = options.config.wire.queue_max_items;
  options.storage.queue_max_bytes = options.config.wire.queue_max_bytes;
  options.storage.blob_inline_threshold = options.config.limits.blob_inline_threshold;
  return options;
}

void sync_limits(DaemonOptions& options) {
  options.storage.limits = options.config.limits;
  options.storage.retry_horizon_R = options.config.retry_horizon_R;
  options.storage.queue_max_items = options.config.wire.queue_max_items;
  options.storage.queue_max_bytes = options.config.wire.queue_max_bytes;
  options.storage.blob_inline_threshold = options.config.limits.blob_inline_threshold;
}

Daemon::Daemon(DaemonOptions options) {
  auto root = std::filesystem::temp_directory_path() / "vesta-it-XXXXXX";
  std::string pattern = root.string();
  dir_ = ::mkdtemp(pattern.data());
  fs_ = fs::make_posix_fs();
  options.storage.dir = dir_ + "/store";
  options.storage.clock = &clock_;
  EXPECT_TRUE(fs_->mkdir(options.storage.dir).ok());
  std::array<std::byte, 16> uuid{};
  uuid[0] = std::byte{9};
  EXPECT_TRUE(storage::format_store(*fs_, options.storage.dir, uuid).ok());
  auto manifest = storage::Manifest::load(*fs_, options.storage.dir);
  if (!manifest) std::abort();
  manifest->settings = {options.storage.K, options.storage.retry_horizon_R,
                        options.storage.segment_max_bytes, options.storage.limits.max_record_bytes,
                        options.storage.blob_inline_threshold};
  EXPECT_TRUE(storage::Manifest::publish(*fs_, options.storage.dir, *manifest).ok());
  auto opened = storage::Engine::open(*fs_, options.storage);
  EXPECT_TRUE(opened.has_value()) << (opened ? "" : opened.error().msg);
  if (!opened) std::abort();
  engine_ = std::move(*opened);
  cache_ = std::make_unique<cache::Cache>(
      cache::CacheConfig{}, [] { return cache::make_lru(); },
      [](const cache::Key&) -> Result<std::string> { return make_error(Code::kNotFound); },
      cache::CostModel{}, clock_);
  server_ = std::make_unique<net::Server>(*engine_, *cache_, std::move(options.config), clock_);
  runner_ = std::jthread([this] { server_->run(); });
}

Daemon::~Daemon() {
  server_->stop();
  runner_.join();
  server_.reset();
  engine_->shutdown();
  engine_.reset();
  std::error_code ignored;
  std::filesystem::remove_all(dir_, ignored);
}

uint16_t Daemon::port() const { return server_->bound_port(); }

}
