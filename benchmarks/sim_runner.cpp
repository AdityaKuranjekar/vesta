// sim_runner: deterministic virtual-clock replay of a workload trace through Engine and Cache
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vesta/cache/cache.h"
#include "vesta/common/clock.h"
#include "vesta/fs/crash_fs.h"
#include "vesta/fs/delayed_fs.h"
#include "vesta/fs/fs.h"
#include "vesta/net/json.h"
#include "vesta/storage/engine.h"

namespace {

using namespace vesta;

constexpr int64_t kMaxPayloadBytes = 8 << 20;
constexpr double kBandwidthBytesPerMs = 150.0 * 1024 * 1024 / 1000;
constexpr const char* kHeader =
    "policy,budget_pct,cold_ms,seed,hit_rate,byte_hit_rate,stall_p50_ms,stall_p95_ms,"
    "stall_p99_ms,wasted_prefetch_bytes,throughput_ops,rss_mb";

struct Args {
  std::string trace;
  std::string tenant;
  std::string policy = "lru";
  double budget = 25.0;
  double cold = 50.0;
  uint64_t seed = 1;
  bool header = false;
};

struct Event {
  std::string op;
  std::string tenant;
  std::string session;
  session::Lifecycle lifecycle = session::Lifecycle::kIdle;
  std::string reason;
  int64_t ts_ms = 0;
  uint64_t version = 0;
  uint64_t payload_bytes = 0;
  uint64_t payload_seed = 0;
  std::optional<int64_t> resume_at_ms;
};

struct Payload {
  uint64_t bytes = 0;
  uint64_t seed = 0;
};

using SessionId = std::pair<std::string, std::string>;

int64_t int_field(const net::JsonValue& v, const char* name, int64_t fallback = 0) {
  const auto* f = v.get(name);
  return f != nullptr && f->kind() == net::JsonValue::Kind::kInt ? f->as_int() : fallback;
}

std::string str_field(const net::JsonValue& v, const char* name) {
  const auto* f = v.get(name);
  return f != nullptr && f->kind() == net::JsonValue::Kind::kString ? f->as_string()
                                                                    : std::string();
}

bool load_trace(const std::string& path, std::vector<Event>& out) {
  std::ifstream in(path);
  if (!in) {
    std::fprintf(stderr, "sim_runner: cannot open trace %s\n", path.c_str());
    return false;
  }
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    auto parsed = net::parse_strict(line, net::JsonLimits{});
    if (!parsed) {
      std::fprintf(stderr, "sim_runner: bad trace line: %s\n", parsed.error().msg.c_str());
      return false;
    }
    Event e;
    e.op = str_field(*parsed, "op");
    e.tenant = str_field(*parsed, "tenant");
    e.session = str_field(*parsed, "session");
    e.reason = str_field(*parsed, "reason");
    e.ts_ms = int_field(*parsed, "ts_ms", -1);
    const auto version = int_field(*parsed, "version", -1);
    const auto bytes = int_field(*parsed, "payload_bytes", -1);
    const auto seed = int_field(*parsed, "payload_seed", -1);
    const auto lifecycle = session::parse_lifecycle(str_field(*parsed, "lifecycle"));
    const bool write = e.op == "create" || e.op == "commit";
    const bool hint = e.op == "set_lifecycle";
    if (parsed->get("expected_resume_at_ms") != nullptr) {
      e.resume_at_ms = int_field(*parsed, "expected_resume_at_ms", -1);
    }
    if ((!write && !hint && e.op != "get") || !lifecycle || e.tenant.empty() || e.session.empty() ||
        version <= 0 || e.ts_ms < 0 || (!out.empty() && e.ts_ms < out.back().ts_ms) ||
        (write && (bytes <= 0 || seed < 0)) ||
        (parsed->get("payload_bytes") && (bytes <= 0 || bytes > kMaxPayloadBytes)) ||
        (e.resume_at_ms &&
         (!hint || *lifecycle != session::Lifecycle::kWaitingTool || *e.resume_at_ms < e.ts_ms))) {
      std::fprintf(stderr, "sim_runner: invalid trace event %zu\n", out.size() + 1);
      return false;
    }
    e.lifecycle = *lifecycle;
    e.version = static_cast<uint64_t>(version);
    e.payload_bytes = bytes > 0 ? static_cast<uint64_t>(bytes) : 0;
    e.payload_seed = seed >= 0 ? static_cast<uint64_t>(seed) : 0;
    out.push_back(std::move(e));
  }
  if (in.bad() || out.empty()) {
    std::fprintf(stderr, "sim_runner: empty or unreadable trace\n");
    return false;
  }
  return true;
}

uint64_t mix(uint64_t x) {
  x += 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  return x ^ (x >> 31);
}

cache::Key make_key(const std::string& tenant, const std::string& session, uint64_t version,
                    const Payload& payload) {
  cache::Key key;
  key.tenant = tenant;
  key.session = session;
  key.version = version;
  std::memcpy(key.digest.data(), &payload.seed, sizeof(payload.seed));
  std::memcpy(key.digest.data() + 8, &payload.bytes, sizeof(payload.bytes));
  return key;
}

double percentile(std::vector<double>& values, double p) {
  if (values.empty()) return 0.0;
  const auto rank = static_cast<size_t>(std::ceil(p * static_cast<double>(values.size())));
  return values[std::min(values.size(), std::max<size_t>(1, rank)) - 1];
}

double rss_mb() {
  std::ifstream in("/proc/self/status");
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("VmHWM:", 0) == 0) {
      return std::strtod(line.c_str() + 6, nullptr) / 1024.0;
    }
  }
  return 0.0;
}

std::unique_ptr<cache::CachePolicy> make_policy(const std::string& name, uint64_t capacity) {
  if (name == "lru") return cache::make_lru();
  if (name == "gdsf") return cache::make_gdsf();
  if (name == "arc") return cache::make_arc(capacity);
  if (name == "retention") return cache::make_retention(cache::RetentionParams{});
  if (name == "prefetch") return cache::make_prefetch(cache::RetentionParams{});
  return nullptr;
}

class ScratchDirectory {
 public:
  ScratchDirectory()
      : path_((std::filesystem::temp_directory_path() / "vesta-sim-XXXXXX").string()) {
    if (!::mkdtemp(path_.data())) throw std::runtime_error("cannot create scratch directory");
  }
  ~ScratchDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }
  const std::string& path() const { return path_; }

 private:
  std::string path_;
};

class PayloadDisk {
 public:
  PayloadDisk(fs::Fs& backing, fs::Fs& delayed, const std::string& dir, uint64_t seed)
      : backing_(backing), delayed_(delayed), dir_(dir), seed_(seed) {}

  Result<std::string> load(const Payload& payload) {
    const auto path =
        dir_ + "/" + std::to_string(payload.seed) + "_" + std::to_string(payload.bytes);
    auto exists = backing_.exists(path);
    if (!exists) return std::unexpected(exists.error());
    if (!*exists) {
      auto file = backing_.open(path, fs::OpenMode::kCreateExcl);
      if (!file) return std::unexpected(file.error());
      std::array<std::byte, 65536> chunk;
      uint64_t state = mix(payload.seed ^ seed_);
      for (uint64_t written = 0; written < payload.bytes;) {
        const auto count = std::min<uint64_t>(chunk.size(), payload.bytes - written);
        for (size_t i = 0; i < count; i += sizeof(state)) {
          state = mix(state);
          std::memcpy(chunk.data() + i, &state, std::min(sizeof(state), count - i));
        }
        if (auto status = fs::write_all(**file, written, std::span(chunk).first(count));
            !status.ok()) {
          return std::unexpected(status);
        }
        written += count;
      }
    }

    auto file = delayed_.open(path, fs::OpenMode::kRead);
    if (!file) return std::unexpected(file.error());
    std::string out(payload.bytes, '\0');
    auto got = (*file)->read_at(0, std::as_writable_bytes(std::span(out)));
    if (!got) return std::unexpected(got.error());
    if (*got != payload.bytes) return make_error(Code::kCorruption, "short payload read");
    return out;
  }

 private:
  fs::Fs& backing_;
  fs::Fs& delayed_;
  const std::string& dir_;
  uint64_t seed_;
};

template <typename T>
bool parse_number(std::string_view text, T& out) {
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, out);
  return parsed.ec == std::errc{} && parsed.ptr == end;
}

bool parse_args(int argc, char** argv, Args& args) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    const char* v = nullptr;
    if (a == "--header") {
      args.header = true;
    } else if (a == "--trace" && (v = next())) {
      args.trace = v;
    } else if (a == "--tenant" && (v = next())) {
      args.tenant = v;
    } else if (a == "--policy" && (v = next())) {
      args.policy = v;
    } else if (a == "--budget" && (v = next()) && parse_number(v, args.budget)) {
    } else if (a == "--cold" && (v = next()) && parse_number(v, args.cold)) {
    } else if (a == "--seed" && (v = next()) && parse_number(v, args.seed)) {
    } else {
      std::fprintf(stderr, "sim_runner: bad argument %s\n", a.c_str());
      return false;
    }
  }
  if (args.trace.empty() || !(args.budget > 0.0 && args.budget <= 100.0) ||
      !(args.cold >= 0.0 && args.cold <= std::numeric_limits<int32_t>::max()) ||
      make_policy(args.policy, 1) == nullptr) {
    std::fprintf(stderr,
                 "usage: sim_runner --trace f.jsonl --policy lru|gdsf|arc|retention|prefetch "
                 "--budget pct --cold ms --seed n [--tenant name] [--header]\n");
    return false;
  }
  return true;
}

struct Prefetch {
  int64_t ready_at_ms;
  cache::Key key;
};

struct Session {
  uint64_t engine_version = 0;
  uint64_t payload_version = 0;
  Payload payload;
  bool demanded = false;
};

uint64_t peak_working_set(const std::vector<Event>& events) {
  std::map<SessionId, uint64_t> active;
  uint64_t bytes = 0;
  uint64_t peak = 0;
  for (const auto& e : events) {
    auto& current = active[{e.tenant, e.session}];
    if (e.op == "create" || e.op == "commit") {
      bytes -= current;
      if (e.payload_bytes > std::numeric_limits<uint64_t>::max() - bytes) {
        throw std::runtime_error("trace working set overflows");
      }
      current = e.payload_bytes;
      bytes += current;
    }
    if (e.lifecycle == session::Lifecycle::kComplete) {
      bytes -= current;
      current = 0;
    }
    peak = std::max(peak, bytes);
  }
  return peak;
}

std::string describe(const Payload& payload) {
  return std::to_string(payload.seed) + ":" + std::to_string(payload.bytes);
}

}

namespace vesta::cache::detail {
bool set_prefetch_fill(bool active);
}

int main(int argc, char** argv) try {
  Args args;
  if (!parse_args(argc, argv, args)) return 2;
  std::vector<Event> events;
  if (!load_trace(args.trace, events)) return 1;

  cache::CacheConfig config;
  const auto working_set = peak_working_set(events);
  config.capacity = static_cast<uint64_t>(working_set * (args.budget / 100.0L));
  for (const auto& e : events) config.per_tenant_quota.try_emplace(e.tenant, 0);
  const auto quota = config.capacity / config.per_tenant_quota.size();
  for (auto& [tenant, limit] : config.per_tenant_quota) limit = quota;

  ScratchDirectory scratch;
  FakeClock clock(0);
  auto posix = fs::make_posix_fs();
  const cache::CostModel cost{args.cold, kBandwidthBytesPerMs};
  fs::DelayedFs delayed(*posix, {cost.seek_ms, cost.bw_bytes_per_ms},
                        [&clock](int64_t micros) { clock.advance_us(micros); });
  PayloadDisk disk(*posix, delayed, scratch.path(), args.seed);

  storage::Options options;
  options.dir = "w";
  options.clock = &clock;
  options.manual_writer = true;
  fs::CrashFs engine_fs(args.seed);
  for (const auto& status : {engine_fs.mkdir("w"), engine_fs.sync_dir(".")}) {
    if (!status.ok()) throw std::runtime_error(status.msg);
  }
  auto opened = storage::Engine::open(engine_fs, options);
  if (!opened) throw std::runtime_error(opened.error().msg);
  auto& engine = **opened;

  std::map<SessionId, Session> sessions;
  cache::Cache cache(
      config, [&] { return make_policy(args.policy, quota); },
      [&](const cache::Key& key) -> Result<std::string> {
        const auto& state = sessions.at({key.tenant, key.session});
        if (state.payload_version != key.version) {
          return make_error(Code::kNotFound, "payload version changed");
        }
        return disk.load(state.payload);
      },
      cost, clock);

  std::map<SessionId, Prefetch> pending;
  std::vector<double> resume_stalls;
  uint64_t hits = 0;
  uint64_t gets = 0;
  uint64_t hit_bytes = 0;
  uint64_t get_bytes = 0;
  uint64_t op_counter = 0;

  const auto run_due = [&](int64_t until) {
    for (;;) {
      auto due = pending.end();
      for (auto it = pending.begin(); it != pending.end(); ++it) {
        if (it->second.ready_at_ms < until &&
            (due == pending.end() || it->second.ready_at_ms < due->second.ready_at_ms)) {
          due = it;
        }
      }
      if (due == pending.end()) return;
      clock.set_wall_ms(due->second.ready_at_ms);
      const auto key = std::move(due->second.key);
      pending.erase(due);
      const auto version = engine.get(key.tenant, key.session, std::nullopt, std::nullopt);
      if (!version) throw std::runtime_error(version.error().msg);
      const auto& state = sessions.at({key.tenant, key.session});
      if (version->version != state.engine_version || key.version != state.payload_version) {
        throw std::runtime_error("stale prefetch payload");
      }
      const bool previous = cache::detail::set_prefetch_fill(true);
      const auto got = cache.get(key);
      cache::detail::set_prefetch_fill(previous);
      if (!got) throw std::runtime_error(got.error().msg);
    }
  };

  const auto mutate = [&](const Event& e, Session& state, session::Mutation m) {
    m.tenant = e.tenant;
    m.session = e.session;
    m.expected_version = state.engine_version;
    const uint64_t n = ++op_counter;
    std::memcpy(m.op_id.data(), &n, sizeof(n));
    std::memcpy(m.request_fingerprint.data(), &n, sizeof(n));
    std::optional<Result<session::MutationResult>> result;
    engine.submit(std::move(m), [&](Result<session::MutationResult> r) { result = std::move(r); });
    while (!result && engine.step_batch()) {
    }
    if (!result) throw std::runtime_error("no engine completion");
    if (!*result) throw std::runtime_error(result->error().msg);
    state.engine_version = (**result).version;
  };

  const auto set_lifecycle = [&](const Event& e, Session& state) {
    session::Mutation m;
    m.kind = session::Mutation::Kind::kSetLifecycle;
    m.lifecycle = e.lifecycle;
    m.expected_resume_at_ms = e.resume_at_ms;
    mutate(e, state, std::move(m));
    cache.hint(e.tenant, e.session, cache::Hint{e.lifecycle, e.resume_at_ms});
  };

  const auto started = std::chrono::steady_clock::now();
  size_t event_number = 0;
  for (const auto& e : events) {
    ++event_number;
    try {
      run_due(e.ts_ms);
      clock.set_wall_ms(e.ts_ms);
      const SessionId id{e.tenant, e.session};
      auto& state = sessions[id];
      if (e.op == "create" || e.op == "commit") {
        if (e.version != state.payload_version + 1 ||
            (e.op == "create") != (state.engine_version == 0)) {
          throw std::runtime_error("unexpected payload version");
        }
        pending.erase(id);
        if (e.op == "create") {
          mutate(e, state, session::Mutation{});
          set_lifecycle(e, state);
        }
        state.payload = Payload{e.payload_bytes, e.payload_seed};
        session::Mutation m;
        m.kind = session::Mutation::Kind::kCommit;
        m.patches.push_back(
            {session::Patch::Kind::kSet, "payload", session::Item{describe(state.payload)}});
        mutate(e, state, std::move(m));
        state.payload_version = e.version;
        state.demanded = false;
        continue;
      }
      if (e.version != state.payload_version) throw std::runtime_error("unknown payload version");
      const auto key = make_key(e.tenant, e.session, e.version, state.payload);
      if (e.op == "set_lifecycle") {
        pending.erase(id);
        set_lifecycle(e, state);
        if (args.policy == "prefetch" && e.resume_at_ms && state.demanded) {
          const auto delay_ms = cost.cost(state.payload.bytes);
          const auto lead = static_cast<int64_t>(std::ceil(2 * delay_ms));
          const auto duration = static_cast<int64_t>(std::ceil(delay_ms));
          const auto start = std::max(e.ts_ms, *e.resume_at_ms - lead);
          if (duration <= *e.resume_at_ms - start) {
            pending.emplace(id, Prefetch{start + duration, key});
          }
        }
        continue;
      }

      const auto version = engine.get(e.tenant, e.session, std::nullopt, std::nullopt);
      if (!version) throw std::runtime_error(version.error().msg);
      const auto& descriptor = version->state.at("payload").front().v;
      if (std::get<std::string>(descriptor) != describe(state.payload) ||
          (e.payload_bytes != 0 && e.payload_bytes != state.payload.bytes)) {
        throw std::runtime_error("trace payload differs from engine payload");
      }
      const auto before = cache.stats(e.tenant).hits;
      const auto t0 = clock.steady_us();
      auto got = cache.get(key);
      const auto stall_us = clock.steady_us() - t0;
      if (!got) throw std::runtime_error(got.error().msg);
      state.demanded = true;
      if (!args.tenant.empty() && e.tenant != args.tenant) continue;
      ++gets;
      get_bytes += (*got)->size();
      if (cache.stats(e.tenant).hits > before) {
        ++hits;
        hit_bytes += (*got)->size();
      }
      if (e.reason == "resume") resume_stalls.push_back(static_cast<double>(stall_us) / 1000.0);
    } catch (const std::exception& error) {
      throw std::runtime_error("event " + std::to_string(event_number) + ": " + error.what());
    }
  }
  const auto elapsed =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

  uint64_t wasted = 0;
  for (const auto& [tenant, limit] : config.per_tenant_quota) {
    if (!args.tenant.empty() && tenant != args.tenant) continue;
    wasted += cache.stats(tenant).wasted_prefetch;
  }
  engine.shutdown();

  std::sort(resume_stalls.begin(), resume_stalls.end());
  if (args.header) std::printf("%s\n", kHeader);
  std::printf("%s,%g,%g,%llu,%.6f,%.6f,%.3f,%.3f,%.3f,%llu,%.1f,%.1f\n", args.policy.c_str(),
              args.budget, args.cold, static_cast<unsigned long long>(args.seed),
              gets ? static_cast<double>(hits) / static_cast<double>(gets) : 0.0,
              get_bytes ? static_cast<double>(hit_bytes) / static_cast<double>(get_bytes) : 0.0,
              percentile(resume_stalls, 0.50), percentile(resume_stalls, 0.95),
              percentile(resume_stalls, 0.99), static_cast<unsigned long long>(wasted),
              elapsed > 0.0 ? static_cast<double>(events.size()) / elapsed : 0.0, rss_mb());
  return 0;
} catch (const std::exception& error) {
  std::fprintf(stderr, "sim_runner: %s\n", error.what());
  return 1;
}
