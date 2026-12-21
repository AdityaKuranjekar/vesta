// config: parse daemon and tenant settings and validate startup caps
#include "config.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>

namespace vesta::daemon {
namespace {

std::string trim(std::string_view text) {
  const auto start = text.find_first_not_of(" \t\r");
  if (start == text.npos) return {};
  return std::string(text.substr(start, text.find_last_not_of(" \t\r") - start + 1));
}

std::map<std::string, std::string> read_settings(const std::filesystem::path& path) {
  std::ifstream file(path);
  if (!file) throw std::runtime_error("cannot open settings file");
  std::map<std::string, std::string> values;
  for (std::string line; std::getline(file, line);) {
    line = trim(line);
    if (line.empty() || line.starts_with('#')) continue;
    const auto equal = line.find('=');
    if (equal == line.npos) throw std::runtime_error("expected key=value");
    auto key = trim(std::string_view(line).substr(0, equal));
    auto value = trim(std::string_view(line).substr(equal + 1));
    if (key.empty() || value.empty() || !values.emplace(std::move(key), std::move(value)).second) {
      throw std::runtime_error("empty or duplicate setting");
    }
  }
  if (file.bad()) throw std::runtime_error("cannot read settings file");
  return values;
}

template <class T>
void parse_number(std::string_view text, T& value) {
  const auto end = text.data() + text.size();
  auto [ptr, ec] = std::from_chars(text.data(), end, value);
  if (ec != std::errc{} || ptr != end) throw std::runtime_error("invalid numeric setting");
}

asio::ip::tcp::endpoint endpoint(std::string_view text) {
  const auto colon = text.rfind(':');
  if (colon == text.npos) throw std::runtime_error("expected address:port");
  auto host = text.substr(0, colon);
  if (host.starts_with('[') && host.ends_with(']')) host = host.substr(1, host.size() - 2);
  uint16_t port = 0;
  parse_number(text.substr(colon + 1), port);
  return {asio::ip::make_address(host), port};
}

}

Settings load_config(const char* path) {
  Settings settings;
  auto& [net, storage, cache, management] = settings;
  net.port = 7070;
  storage.dir = "vesta-data";
  auto values = read_settings(path);
  if (auto entry = values.extract("data_dir")) storage.dir = std::move(entry.mapped());
  if (auto entry = values.extract("listen_addr")) {
    auto address = endpoint(entry.mapped());
    net.listen_address = address.address().to_string();
    net.port = address.port();
  }
  if (auto entry = values.extract("mgmt_addr")) management = endpoint(entry.mapped());
  auto tenant_file = std::filesystem::path(path).parent_path() / "tenants.toml";
  if (auto entry = values.extract("tenants_file")) {
    tenant_file = std::filesystem::path(path).parent_path() / entry.mapped();
  }
  net.tenant_tokens = read_settings(tenant_file);
  if (net.tenant_tokens.empty()) throw std::runtime_error("tenant settings are empty");

  auto& w = net.wire;
  auto& j = net.json;
  auto& l = net.limits;
  std::map<std::string, std::function<void(std::string_view)>> numeric;
  auto bind = [&numeric](std::string key, auto& target) {
    numeric.emplace(std::move(key),
                    [&target](std::string_view text) { parse_number(text, target); });
  };
  bind("io_threads", net.io_threads);
  bind("max_frame_bytes", w.max_frame_bytes);
  bind("max_response_bytes", w.max_response_bytes);
  bind("max_connections", w.max_connections);
  bind("max_queue_depth", w.queue_max_items);
  bind("max_queue_bytes", w.queue_max_bytes);
  bind("queue_timeout_ms", w.queue_timeout_ms);
  bind("request_timeout_ms", w.request_timeout_ms);
  bind("partial_frame_timeout_ms", w.partial_frame_timeout_ms);
  bind("outbound_bytes_cap", w.outbound_bytes_cap);
  bind("hint_ttl_ms", w.hint_ttl_ms);
  bind("max_json_depth", j.max_depth);
  bind("max_json_string_bytes", j.max_string_bytes);
  bind("max_json_total_bytes", j.max_total_bytes);
  bind("max_id_bytes", l.max_id_bytes);
  bind("max_key_bytes", l.max_key_bytes);
  bind("max_patch_ops", l.max_patches);
  bind("max_checkpoints", l.max_checkpoints);
  bind("max_item_bytes", l.max_item_bytes);
  bind("max_session_bytes", l.max_session_bytes);
  l.max_get_bytes = w.max_response_bytes;
  bind("max_get_bytes", l.max_get_bytes);
  bind("max_blob_chunk_bytes", l.blob_chunk_bytes);
  bind("max_record_bytes", l.max_record_bytes);
  bind("blob_inline_threshold_bytes", l.blob_inline_threshold);
  bind("wal_segment_bytes", storage.segment_max_bytes);
  bind("retain_versions_k", storage.K);
  bind("retry_horizon_records", net.retry_horizon_R);
  bind("batch_max_records", storage.batch_max_records);
  bind("batch_max_us", storage.batch_max_us);
  bind("blob_grace_ms", storage.blob_grace_ms);
  bind("cache_capacity_bytes", cache.capacity);
  bind("cache_shared_reserve_bytes", cache.shared_reserve);

  for (const auto& [key, value] : values) {
    const auto setting = numeric.find(key);
    if (setting == numeric.end()) throw std::runtime_error("unknown daemon setting");
    setting->second(value);
  }
  if (!values.contains("max_get_bytes")) l.max_get_bytes = w.max_response_bytes;
  if (cache.capacity <= cache.shared_reserve ||
      cache.capacity - cache.shared_reserve < net.tenant_tokens.size()) {
    throw std::runtime_error("invalid cache capacity or tenant quotas");
  }
  const auto quota = (cache.capacity - cache.shared_reserve) / net.tenant_tokens.size();
  for (const auto& entry : net.tenant_tokens) cache.per_tenant_quota.emplace(entry.first, quota);

  storage.limits = l;
  storage.blob_inline_threshold = l.blob_inline_threshold;
  storage.retry_horizon_R = net.retry_horizon_R;
  storage.queue_max_items = w.queue_max_items;
  storage.queue_max_bytes = w.queue_max_bytes;
  auto status = net::validate_config(net, storage);
  if (!status.ok()) throw std::runtime_error(status.msg);
  return settings;
}

}
