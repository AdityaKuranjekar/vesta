// bench_commit: durable WAL throughput and data syncs per published batch

#include <benchmark/benchmark.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "vesta/fs/fs.h"
#include "vesta/metrics/metrics.h"
#include "vesta/storage/engine.h"
#include "vesta/storage/manifest.h"

namespace {

using namespace vesta;

class ScratchDirectory {
 public:
  ScratchDirectory() {
    auto pattern = (std::filesystem::temp_directory_path() / "vesta-bench-commit-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) {
      throw std::runtime_error("cannot create benchmark data directory");
    }
    path_ = std::move(pattern);
  }

  ~ScratchDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  const std::string& path() const { return path_; }

 private:
  std::string path_;
};

class WalFile final : public fs::File {
 public:
  WalFile(std::unique_ptr<fs::File> file, uint64_t& syncs)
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
      ++syncs_;
    }
    return status;
  }
  Status sync_all() override { return file_->sync_all(); }
  Result<uint64_t> size() override { return file_->size(); }
  Status truncate(uint64_t size) override { return file_->truncate(size); }

 private:
  std::unique_ptr<fs::File> file_;
  uint64_t& syncs_;
};

class PosixWithWalSyncCount final : public fs::Fs {
 public:
  Result<std::unique_ptr<fs::File>> open(const std::string& path, fs::OpenMode mode) override {
    auto file = posix_->open(path, mode);
    if (!file || !path.ends_with(".wal")) {
      return file;
    }
    return std::make_unique<WalFile>(std::move(*file), wal_syncs);
  }
  Status (rename)(const std::string& from, const std::string& to) override {
    return posix_->rename(from, to);
  }
  Status (unlink)(const std::string& path) override { return posix_->unlink(path); }
  Status sync_dir(const std::string& dir) override { return posix_->sync_dir(dir); }
  Status mkdir(const std::string& path) override { return posix_->mkdir(path); }
  Result<std::vector<std::string>> list(const std::string& dir) override {
    return posix_->list(dir);
  }
  Result<bool> exists(const std::string& path) override { return posix_->exists(path); }
  Status lock_exclusive(const std::string& path) override { return posix_->lock_exclusive(path); }

  uint64_t wal_syncs = 0;

 private:
  std::unique_ptr<fs::Fs> posix_ = fs::make_posix_fs();
};

struct BatchResult {
  uint32_t acknowledged = 0;
  std::string failure;
};

void submit_batch(storage::Engine& engine, uint32_t records, uint64_t version, uint64_t& op_id,
                  BatchResult& batch) {
  batch = {};
  for (uint32_t i = 0; i < records; ++i) {
    session::Mutation mutation;
    mutation.kind = version == 0 ? session::Mutation::Kind::kCreate
                                 : session::Mutation::Kind::kCommit;
    mutation.tenant = "benchmark";
    mutation.session = "session-" + std::to_string(i);
    mutation.expected_version = version;
    ++op_id;
    std::memcpy(mutation.op_id.data(), &op_id, sizeof(op_id));
    std::memcpy(mutation.request_fingerprint.data(), &op_id, sizeof(op_id));
    if (version != 0) {
      mutation.patches.push_back(
          {session::Patch::Kind::kSet, "state", session::Item{std::string(1024, 'v')}});
    }
    engine.submit(std::move(mutation), [&batch, version](Result<session::MutationResult> result) {
      if (!result) {
        batch.failure = result.error().msg;
      } else if (result->version != version + 1) {
        batch.failure = "unexpected acknowledged version";
      } else {
        ++batch.acknowledged;
      }
    });
  }
  while (batch.acknowledged < records && engine.step_batch()) {
  }
  if (batch.acknowledged != records) {
    throw std::runtime_error("commit batch incomplete: " + batch.failure);
  }
}

void BM_Commit(benchmark::State& state) try {
  const auto records = static_cast<uint32_t>(state.range(0));
  ScratchDirectory scratch;
  PosixWithWalSyncCount fs;
  const auto uuid = fs::random_uuid();
  if (!uuid) {
    state.SkipWithError(uuid.error().msg.c_str());
    return;
  }
  const auto formatted = storage::format_store(fs, scratch.path(), *uuid);
  if (!formatted.ok()) {
    state.SkipWithError(formatted.msg.c_str());
    return;
  }
  metrics::Registry metrics;
  storage::Options options;
  options.dir = scratch.path();
  options.batch_max_records = records;
  options.manual_writer = true;
  options.metrics = &metrics;
  BatchResult batch;
  auto engine = storage::Engine::open(fs, options);
  if (!engine) {
    state.SkipWithError(engine.error().msg.c_str());
    return;
  }

  uint64_t op_id = 0;
  uint64_t version = 0;
  submit_batch(**engine, records, version++, op_id, batch);
  const auto& batches = metrics.histogram("vesta_fsync_batch_records");
  const auto& latency = metrics.histogram("vesta_commit_latency_seconds");
  const auto initial_batches = batches.count();
  const auto initial_records = batches.sum();
  const auto initial_latency_count = latency.count();
  const auto initial_latency_sum = latency.sum();
  const auto initial_syncs = fs.wal_syncs;
  const char* histogram_out = std::getenv("VESTA_COMMIT_HISTOGRAM_OUT");
  const bool export_histogram = histogram_out != nullptr && histogram_out[0] != '\0';
  const std::string before_prometheus = export_histogram ? metrics.render_prometheus() : std::string{};

  for (auto iteration : state) {
    (void)iteration;
    submit_batch(**engine, records, version++, op_id, batch);
  }

  const auto committed = batches.sum() - initial_records;
  const auto batch_count = batches.count() - initial_batches;
  const auto latency_count = latency.count() - initial_latency_count;
  const auto latency_sum_us = latency.sum() - initial_latency_sum;
  const auto syncs = fs.wal_syncs - initial_syncs;
  if (committed != static_cast<uint64_t>(state.iterations()) * records ||
      batch_count == 0 || syncs < batch_count || latency_count != batch_count) {
    state.SkipWithError("acknowledged records, published batches or WAL syncs did not match");
    return;
  }
  if (export_histogram) {
    std::ofstream out(histogram_out, std::ios::app);
    if (!out) {
      state.SkipWithError("cannot open VESTA_COMMIT_HISTOGRAM_OUT");
      return;
    }
    out << "# VESTA_BENCH_HISTOGRAM queued_records=" << records
        << " iterations=" << state.iterations()
        << " committed_records=" << committed
        << " batches=" << batch_count
        << " wal_syncs=" << syncs
        << " latency_count=" << latency_count
        << " latency_sum_us=" << latency_sum_us
        << " phase=before\n"
        << before_prometheus
        << "# VESTA_BENCH_HISTOGRAM queued_records=" << records
        << " phase=after\n"
        << metrics.render_prometheus();
  }
  state.counters["records/s"] = benchmark::Counter(committed, benchmark::Counter::kIsRate);
  state.counters["syncs/batch"] = static_cast<double>(syncs) / batch_count;
} catch (const std::exception& error) {
  state.SkipWithError(error.what());
}

BENCHMARK(BM_Commit)->ArgName("queued_records")->Arg(1)->Arg(64)->UseRealTime();

}
