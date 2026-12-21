// vestactl: control CLI entry point
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "vesta/common/clock.h"
#include "vesta/fs/fs.h"
#include "vesta/net/frame.h"
#include "vesta/net/json.h"
#include "vesta/storage/engine.h"
#include "vesta/storage/manifest.h"

namespace {

constexpr int kTimeoutMs = 5000;

class Connection {
 public:
  Connection(const std::string& host, uint16_t port) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (fd_ < 0 || ::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1 ||
        ::connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      if (fd_ >= 0) ::close(fd_);
      fd_ = -1;
    }
  }
  ~Connection() {
    if (fd_ >= 0) ::close(fd_);
  }
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;

  bool ok() const { return fd_ >= 0; }

  bool call(const std::string& json, std::string& reply) {
    const auto bytes = vesta::net::encode_frame(
        {vesta::net::kProtocolVersion, vesta::net::kKindRequest, next_id_++, json});
    size_t sent = 0;
    while (sent < bytes.size()) {
      const auto n = ::send(fd_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
      if (n <= 0) return false;
      sent += static_cast<size_t>(n);
    }
    std::vector<std::byte> buf(vesta::net::kFrameHeaderLen);
    if (!read_exact(buf.data(), buf.size())) return false;
    uint32_t size = 0;
    for (size_t i = 0; i < 4; ++i) size = (size << 8U) | std::to_integer<uint8_t>(buf[i]);
    buf.resize(vesta::net::kFrameHeaderLen + size);
    if (!read_exact(buf.data() + vesta::net::kFrameHeaderLen, size)) return false;
    auto [status, frame] = vesta::net::parse_frame(buf, size, nullptr);
    if (status != vesta::net::FrameStatus::kOk) return false;
    reply = std::move(frame.json);
    return true;
  }

 private:
  bool read_exact(std::byte* out, size_t size) {
    size_t got = 0;
    while (got < size) {
      pollfd p{fd_, POLLIN, 0};
      if (::poll(&p, 1, kTimeoutMs) <= 0) return false;
      const auto n = ::recv(fd_, out + got, size - got, 0);
      if (n <= 0) return false;
      got += static_cast<size_t>(n);
    }
    return true;
  }

  int fd_ = -1;
  uint64_t next_id_ = 1;
};

bool reply_ok(const std::string& json) {
  auto parsed = vesta::net::parse_strict(json, {});
  return parsed && parsed->get("status") && parsed->get("status")->as_string() == "OK";
}

std::string quote(const std::string& text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + "\"";
}

int usage() {
  std::cerr << "Usage: vestactl health|stats --addr host:port --tenant ID --token-file PATH\n"
               "       vestactl snapshot --dir STORE_DIR\n";
  return 2;
}

int run_remote(const std::string& command, const std::map<std::string, std::string>& flags) {
  const auto addr = flags.find("--addr");
  const auto tenant = flags.find("--tenant");
  const auto token_file = flags.find("--token-file");
  if (addr == flags.end() || tenant == flags.end() || token_file == flags.end()) return usage();
  const auto colon = addr->second.rfind(':');
  if (colon == std::string::npos) return usage();
  const auto host = addr->second.substr(0, colon);
  const auto port = std::stoul(addr->second.substr(colon + 1));
  if (port == 0 || port > 65535) return usage();
  std::ifstream in(token_file->second);
  std::string token;
  if (!std::getline(in, token) || token.empty()) {
    std::cerr << "vestactl: cannot read token file\n";
    return 1;
  }
  Connection conn(host == "localhost" ? "127.0.0.1" : host, static_cast<uint16_t>(port));
  if (!conn.ok()) {
    std::cerr << "vestactl: cannot connect to " << addr->second << "\n";
    return 1;
  }
  std::string reply;
  const auto auth = R"({"op":"AUTH","tenant_id":)" + quote(tenant->second) + R"(,"token":)" +
                    quote(token) + "}";
  if (!conn.call(auth, reply) || !reply_ok(reply)) {
    std::cerr << "vestactl: authentication failed\n";
    return 1;
  }
  const std::string op = command == "health" ? "HEALTH" : "STATS";
  if (!conn.call(R"({"op":")" + op + R"("})", reply)) {
    std::cerr << "vestactl: request failed\n";
    return 1;
  }
  std::cout << reply << "\n";
  return reply_ok(reply) ? 0 : 1;
}

int run_snapshot(const std::map<std::string, std::string>& flags) {
  const auto dir = flags.find("--dir");
  if (dir == flags.end()) return usage();
  auto fs = vesta::fs::make_posix_fs();
  auto manifest = vesta::storage::Manifest::load(*fs, dir->second);
  if (!manifest) {
    std::cerr << "vestactl: cannot load store manifest\n";
    return 1;
  }
  vesta::RealClock clock;
  vesta::storage::Options options;
  options.dir = dir->second;
  options.clock = &clock;
  options.K = manifest->settings.keep_versions;
  options.retry_horizon_R = manifest->settings.retry_horizon;
  options.segment_max_bytes = manifest->settings.segment_max_bytes;
  options.limits.max_record_bytes = manifest->settings.max_record_bytes;
  options.blob_inline_threshold = manifest->settings.blob_inline_threshold;
  auto opened = vesta::storage::Engine::open(*fs, options);
  if (!opened) {
    std::cerr << "vestactl: cannot open store (" << vesta::code_name(opened.error().code) << ")\n";
    return 1;
  }
  const auto status = (*opened)->snapshot_now();
  (*opened)->shutdown();
  if (!status.ok()) {
    std::cerr << "vestactl: snapshot failed (" << vesta::code_name(status.code) << ")\n";
    return 1;
  }
  std::cout << R"({"status":"OK"})" << "\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) return usage();
  const std::string command = argv[1];
  if (command != "health" && command != "stats" && command != "snapshot") return usage();
  std::map<std::string, std::string> flags;
  for (int i = 2; i < argc; i += 2) {
    if (i + 1 >= argc || std::string_view(argv[i]).substr(0, 2) != "--") return usage();
    flags[argv[i]] = argv[i + 1];
  }
  try {
    return command == "snapshot" ? run_snapshot(flags) : run_remote(command, flags);
  } catch (const std::exception&) {
    return usage();
  }
}
