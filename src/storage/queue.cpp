// queue: bounded mutation admission and single-writer batch collection
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "commit_pipeline.h"
#include "vesta/storage/engine.h"

namespace vesta::storage {

namespace {

struct Pending {
  session::Mutation mutation;
  Completion done;
  uint64_t bytes;
};

uint64_t mutation_bytes(const session::Mutation& mutation) {
  uint64_t bytes = sizeof(Pending) + mutation.tenant.size() + mutation.session.size();
  for (const auto& patch : mutation.patches) {
    bytes += sizeof(patch) + patch.key.size();
    if (patch.value) {
      if (const auto* value = std::get_if<std::string>(&patch.value->v)) {
        bytes += value->size();
      }
    }
  }
  if (mutation.checkpoint) {
    bytes += mutation.checkpoint->name.size();
  }
  return bytes;
}

}

struct Engine::Impl {
  explicit Impl(Options opts)
      : options(std::move(opts)), clock((options.clock != nullptr) ? *options.clock : real_clock) {}

  Code enqueue(Pending& item) {
    {
      std::lock_guard lock(mutex);
      if (!open || !pipeline->write_path_open()) {
        return Code::kUnavailable;
      }
      if (pending.size() >= options.queue_max_items ||
          item.bytes > options.queue_max_bytes - queued_bytes) {
        return Code::kBusy;
      }
      pending.push_back(std::move(item));
      queued_bytes += pending.back().bytes;
      report_queue();
    }
    ready.notify_one();
    return Code::kOk;
  }

  void report_queue() const {
    if (options.metrics != nullptr) {
      options.metrics->gauge("vesta_queue_depth").set(static_cast<int64_t>(pending.size()));
      options.metrics->gauge("vesta_queue_bytes").set(static_cast<int64_t>(queued_bytes));
    }
  }

  std::vector<Pending> collect(bool wait) {
    std::unique_lock lock(mutex);
    if (wait) {
      ready.wait(lock, [this] { return !pending.empty() || !open; });
    }
    std::vector<Pending> batch;
    if (pending.empty()) {
      return batch;
    }

    const int64_t start = clock.steady_us();
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::microseconds(options.batch_max_us);
    while (true) {
      batch.push_back(std::move(pending.front()));
      queued_bytes -= batch.back().bytes;
      pending.pop_front();
      if (batch.size() == options.batch_max_records) {
        break;
      }
      const auto expired = [&] {
        return static_cast<uint64_t>(clock.steady_us()) - static_cast<uint64_t>(start) >=
                   options.batch_max_us ||
               (wait && std::chrono::steady_clock::now() >= deadline);
      };
      if (expired()) {
        break;
      }
      if (wait && pending.empty() && (!ready.wait_until(lock, deadline, [this] {
            return !pending.empty() || !open;
          }) || expired())) {
        break;
      }
      if (pending.empty()) {
        break;
      }
    }
    report_queue();
    return batch;
  }

  bool run_batch(bool wait) {
    auto batch = collect(wait);
    if (batch.empty()) {
      return false;
    }
    std::vector<Submission> submissions;
    submissions.reserve(batch.size());
    for (auto& item : batch) {
      submissions.push_back(
          Submission{.mutation = std::move(item.mutation), .done = std::move(item.done)});
    }
    pipeline->run(std::move(submissions));
    return true;
  }

  const Options options;
  RealClock real_clock;
  Clock& clock;
  mutable std::mutex mutex;
  std::condition_variable ready;
  std::deque<Pending> pending;
  uint64_t queued_bytes = 0;
  bool open = true;
  std::unique_ptr<CommitPipeline> pipeline;
  std::thread writer;
};

Engine::Engine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Engine::~Engine() { shutdown(); }

Result<std::unique_ptr<Engine>> Engine::open(fs::Fs& filesystem, Options options) {
  if (auto status = validate_options(options); !status.ok()) {
    return std::unexpected(status);
  }
  auto engine = std::unique_ptr<Engine>(new Engine(std::make_unique<Impl>(std::move(options))));
  const auto& opts = engine->impl_->options;
  const std::string dir = opts.dir.empty() ? "." : opts.dir;
  const int64_t recovery_started = engine->impl_->clock.steady_us();
  auto manifest = Manifest::load(filesystem, dir);
  Result<std::unique_ptr<CommitPipeline>> pipeline = nullptr;
  if (manifest) {
    RecoveryOptions recovery;
    recovery.settings = ManifestSettings{.keep_versions = opts.K,
                                         .retry_horizon = opts.retry_horizon_R,
                                         .segment_max_bytes = opts.segment_max_bytes,
                                         .max_record_bytes = opts.limits.max_record_bytes,
                                         .blob_inline_threshold = opts.blob_inline_threshold};
    recovery.limits = opts.limits;
    auto recovered = recover_store(filesystem, dir, recovery);
    if (!recovered) {
      return std::unexpected(recovered.error());
    }
    pipeline =
        CommitPipeline::resume(filesystem, opts, engine->impl_->clock, std::move(*recovered));
  } else if (manifest.error().code == Code::kNotFound) {
    pipeline = CommitPipeline::create(filesystem, opts, engine->impl_->clock);
  } else {
    return std::unexpected(manifest.error());
  }
  if (!pipeline) {
    return std::unexpected(pipeline.error());
  }
  engine->impl_->pipeline = std::move(*pipeline);
  if ((opts.metrics != nullptr) && manifest) {
    opts.metrics->histogram("vesta_recovery_seconds")
        .observe(static_cast<uint64_t>(
            std::max<int64_t>(engine->impl_->clock.steady_us() - recovery_started, 0)));
  }
  if (!engine->impl_->options.manual_writer) {
    engine->impl_->writer = std::thread([impl = engine->impl_.get()] {
      while (impl->run_batch(true)) {
      }
    });
  }
  return engine;
}

void Engine::submit(session::Mutation mutation, Completion done) {
  const auto bytes = mutation_bytes(mutation);
  Pending item{.mutation = std::move(mutation), .done = std::move(done), .bytes = bytes};
  const Code code = impl_->enqueue(item);
  if (code != Code::kOk) {
    item.done(make_error(code));
  }
}

bool Engine::step_batch() { return impl_->options.manual_writer && impl_->run_batch(false); }

bool Engine::write_path_open() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->open && impl_->pipeline->write_path_open();
}

Status Engine::snapshot_now() { return impl_->pipeline->snapshot(); }

std::shared_ptr<const Root> Engine::root() const { return impl_->pipeline->root(); }

Result<std::string> Engine::read_blob_for_cache(
    const std::string& tenant, const std::array<std::byte, session::kDigestBytes>& digest,
    uint64_t length) {
  return impl_->pipeline->read_blob(tenant, digest, length);
}

void Engine::shutdown() {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->open = false;
  }
  impl_->ready.notify_one();
  if (impl_->options.manual_writer) {
    while (step_batch()) {
    }
  } else if (impl_->writer.joinable() && impl_->writer.get_id() != std::this_thread::get_id()) {
    impl_->writer.join();
  }
}

}