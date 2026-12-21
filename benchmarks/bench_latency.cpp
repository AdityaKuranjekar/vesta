#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "vesta/fs/fs.h"
#include "vesta/storage/engine.h"
#include "vesta/storage/manifest.h"

namespace {

using namespace vesta;
using Clock = std::chrono::steady_clock;

class WalFile final : public fs::File {
 public:
  WalFile(std::unique_ptr<fs::File> file, std::atomic<uint64_t>& syncs)
      : file_(std::move(file)), syncs_(syncs) {}
  Result<size_t> write_at(uint64_t offset, std::span<const std::byte> data) override {
    return file_->write_at(offset, data);
  }
  Result<size_t> read_at(uint64_t offset, std::span<std::byte> out) override {
    return file_->read_at(offset, out);
  }
  Status sync_data() override {
    auto status = file_->sync_data();
    if (status.ok()) {
      syncs_.fetch_add(1, std::memory_order_relaxed);
    }
    return status;
  }
  Status sync_all() override { return file_->sync_all(); }
  Result<uint64_t> size() override { return file_->size(); }
  Status truncate(uint64_t size) override { return file_->truncate(size); }

 private:
  std::unique_ptr<fs::File> file_;
  std::atomic<uint64_t>& syncs_;
};

class CountingFs final : public fs::Fs {
 public:
  Result<std::unique_ptr<fs::File>> open(const std::string& path, fs::OpenMode mode) override {
    auto file = posix_->open(path, mode);
    if (!file || !path.ends_with(".wal")) {
      return file;
    }
    return std::make_unique<WalFile>(std::move(*file), wal_syncs);
  }
  Status rename(const std::string& from, const std::string& to) override {
    return posix_->rename(from, to);
  }
  Status unlink(const std::string& path) override { return posix_->unlink(path); }
  Status sync_dir(const std::string& dir) override { return posix_->sync_dir(dir); }
  Status mkdir(const std::string& path) override { return posix_->mkdir(path); }
  Result<std::vector<std::string>> list(const std::string& dir) override {
    return posix_->list(dir);
  }
  Result<bool> exists(const std::string& path) override { return posix_->exists(path); }
  Status lock_exclusive(const std::string& path) override { return posix_->lock_exclusive(path); }

  std::atomic<uint64_t> wal_syncs{0};

 private:
  std::unique_ptr<fs::Fs> posix_ = fs::make_posix_fs();
};

std::string make_dir(const std::string& root, const char* tag) {
  auto pattern = (std::filesystem::path(root) / (std::string("vesta-") + tag + "-XXXXXX")).string();
  if (!::mkdtemp(pattern.data())) {
    std::fprintf(stderr, "mkdtemp failed\n");
    std::exit(2);
  }
  return pattern;
}

session::Mutation make_mutation(const std::string& name, uint64_t version, uint64_t op) {
  session::Mutation mutation;
  mutation.kind = version == 0 ? session::Mutation::Kind::kCreate : session::Mutation::Kind::kCommit;
  mutation.tenant = "benchmark";
  mutation.session = name;
  mutation.expected_version = version;
  std::memcpy(mutation.op_id.data(), &op, sizeof(op));
  std::memcpy(mutation.request_fingerprint.data(), &op, sizeof(op));
  if (version != 0) {
    mutation.patches.push_back(
        {session::Patch::Kind::kSet, "state", session::Item{std::string(1024, 'v')}});
  }
  return mutation;
}

struct Waiter {
  std::mutex mutex;
  std::condition_variable cv;
  bool done = false;
  bool ok = false;
  uint64_t version = 0;
};

bool submit_wait(storage::Engine& engine, session::Mutation mutation, uint64_t& version_out) {
  Waiter waiter;
  engine.submit(std::move(mutation), [&waiter](Result<session::MutationResult> result) {
    std::lock_guard lock(waiter.mutex);
    waiter.ok = result.has_value();
    waiter.version = result ? result->version : 0;
    waiter.done = true;
    waiter.cv.notify_one();
  });
  std::unique_lock lock(waiter.mutex);
  waiter.cv.wait(lock, [&] { return waiter.done; });
  version_out = waiter.version;
  return waiter.ok;
}

uint64_t pct(std::vector<uint64_t>& sorted, double p) {
  if (sorted.empty()) {
    return 0;
  }
  auto index = static_cast<size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5);
  return sorted[index];
}

int run_latency(const std::string& root, uint32_t batch, uint32_t threads, double seconds) {
  const auto dir = make_dir(root, "lat");
  CountingFs fs;
  const auto uuid = fs::random_uuid();
  if (!uuid || !storage::format_store(fs, dir, *uuid).ok()) {
    return 2;
  }
  storage::Options options;
  options.dir = dir;
  options.batch_max_records = batch;
  auto engine = storage::Engine::open(fs, options);
  if (!engine) {
    return 2;
  }
  std::atomic<uint64_t> op_counter{0};
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> failures{0};
  std::vector<std::vector<uint64_t>> samples(threads);
  std::vector<std::thread> workers;
  std::atomic<uint32_t> ready{0};
  std::atomic<bool> go{false};
  for (uint32_t t = 0; t < threads; ++t) {
    workers.emplace_back([&, t] {
      const auto name = "session-" + std::to_string(t);
      uint64_t version = 0;
      if (!submit_wait(**engine, make_mutation(name, 0, ++op_counter), version)) {
        ++failures;
        return;
      }
      ready.fetch_add(1);
      while (!go.load()) {
        std::this_thread::yield();
      }
      samples[t].reserve(1 << 16);
      while (!stop.load(std::memory_order_relaxed)) {
        const auto begin = Clock::now();
        uint64_t next = 0;
        if (!submit_wait(**engine, make_mutation(name, version, ++op_counter), next)) {
          ++failures;
          return;
        }
        const auto end = Clock::now();
        version = next;
        samples[t].push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
      }
    });
  }
  while (ready.load() < threads && failures.load() == 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const auto syncs_before = fs.wal_syncs.load();
  const auto start = Clock::now();
  go.store(true);
  std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
  stop.store(true);
  for (auto& worker : workers) {
    worker.join();
  }
  const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
  const auto syncs = fs.wal_syncs.load() - syncs_before;
  std::vector<uint64_t> all;
  for (auto& s : samples) {
    all.insert(all.end(), s.begin(), s.end());
  }
  std::sort(all.begin(), all.end());
  const auto ops = all.size();
  std::printf("%u,%u,%zu,%.3f,%.1f,%.1f,%.1f,%.1f,%llu,%.4f,%llu\n", batch, threads, ops, elapsed,
              static_cast<double>(ops) / elapsed, pct(all, 0.50) / 1000.0, pct(all, 0.99) / 1000.0,
              pct(all, 0.999) / 1000.0, static_cast<unsigned long long>(syncs),
              ops ? static_cast<double>(syncs) / static_cast<double>(ops) : 0.0,
              static_cast<unsigned long long>(failures.load()));
  (**engine).shutdown();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  return failures.load() ? 1 : 0;
}

uint64_t dir_wal_bytes(const std::string& dir) {
  uint64_t total = 0;
  std::error_code ec;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
    if (entry.is_regular_file(ec) && entry.path().extension() == ".wal") {
      total += entry.file_size(ec);
    }
  }
  return total;
}

int run_recovery(const std::string& root, uint64_t records) {
  const auto dir = make_dir(root, "rec");
  const auto copy = dir + "-copy";
  CountingFs fs;
  const auto uuid = fs::random_uuid();
  if (!uuid || !storage::format_store(fs, dir, *uuid).ok()) {
    return 2;
  }
  {
    storage::Options options;
    options.dir = dir;
    options.batch_max_records = 64;
    options.manual_writer = true;
    auto engine = storage::Engine::open(fs, options);
    if (!engine) {
      return 2;
    }
    constexpr uint32_t kSessions = 64;
    uint64_t op = 0;
    uint64_t version = 0;
    uint64_t done = 0;
    while (done < records) {
      uint32_t acked = 0;
      bool bad = false;
      for (uint32_t i = 0; i < kSessions && done + i < records; ++i) {
        (**engine).submit(make_mutation("session-" + std::to_string(i), version, ++op),
                          [&](Result<session::MutationResult> r) {
                            if (r) ++acked; else bad = true;
                          });
      }
      const uint32_t want = static_cast<uint32_t>(std::min<uint64_t>(kSessions, records - done));
      while (acked < want && !bad && (**engine).step_batch()) {
      }
      if (bad || acked != want) {
        std::fprintf(stderr, "fill failed\n");
        return 2;
      }
      done += want;
      if (want == kSessions) {
        ++version;
      } else {
        break;
      }
    }
    std::error_code ec;
    std::filesystem::copy(dir, copy, std::filesystem::copy_options::recursive, ec);
    if (ec) {
      std::fprintf(stderr, "copy failed\n");
      return 2;
    }
    (**engine).shutdown();
  }
  const auto wal_bytes = dir_wal_bytes(copy);
  CountingFs fs2;
  storage::Options options;
  options.dir = copy;
  const auto begin = Clock::now();
  auto engine = storage::Engine::open(fs2, options);
  const auto end = Clock::now();
  if (!engine) {
    std::fprintf(stderr, "reopen failed: %s\n", engine.error().msg.c_str());
    return 2;
  }
  const auto stats = (**engine).stats("benchmark");
  std::printf("%llu,%llu,%.3f,%llu,%llu\n", static_cast<unsigned long long>(records),
              static_cast<unsigned long long>(wal_bytes),
              std::chrono::duration<double, std::milli>(end - begin).count(),
              static_cast<unsigned long long>(stats.sessions),
              static_cast<unsigned long long>(stats.commits));
  (**engine).shutdown();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::remove_all(copy, ec);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 4 && std::strcmp(argv[1], "latency") == 0 && argc >= 6) {
    return run_latency(argv[2], static_cast<uint32_t>(std::atoi(argv[3])),
                       static_cast<uint32_t>(std::atoi(argv[4])), std::atof(argv[5]));
  }
  if (argc >= 4 && std::strcmp(argv[1], "recovery") == 0) {
    return run_recovery(argv[2], std::strtoull(argv[3], nullptr, 10));
  }
  std::fprintf(stderr, "usage: bench_latency latency DIR BATCH THREADS SECONDS | recovery DIR RECORDS\n");
  return 2;
}
