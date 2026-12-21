// commit_pipeline: retry check, apply, encode, append, sync, publish and complete
// SPEC: spec.md#group-commit
#include "commit_pipeline.h"

#include <algorithm>
#include <chrono>
#include <span>
#include <utility>

import vesta.storage.blob_store;

namespace vesta::storage {

Status rotate_snapshot_boundary(fs::Fs& fs, const std::string& wal_dir, wal::SegmentWriter& active,
                                uint64_t cut, const std::function<bool()>& write_path_open,
                                const std::function<void()>& close_write_path);
Status publish_snapshot(fs::Fs& fs, const std::string& dir, std::shared_ptr<const Root> root,
                        const Manifest& manifest, std::span<const Key> tombstones,
                        std::span<const std::tuple<std::string, OpId, Fingerprint,
                                                   session::MutationResult>> retries,
                        const std::function<bool()>& write_path_open,
                        const std::function<void()>& close_write_path);
Status reclaim_snapshot_wal(fs::Fs& fs, const std::string& wal_dir, uint64_t durable_cut,
                            uint64_t retain_from, const std::function<bool()>& write_path_open,
                            const std::function<void()>& close_write_path);

struct CommitPipeline::BlobState {
  BlobState(fs::Fs& fs, std::string dir, Manifest loaded, std::chrono::milliseconds grace,
            std::function<bool()> open, std::function<void()> close)
      : manifest(std::move(loaded)),
        store(fs, std::move(dir), manifest, grace, [] { return std::chrono::steady_clock::now(); },
              std::move(open), std::move(close)) {}

  Manifest manifest;
  BlobStore store;
};

namespace {

bool is_wal_name(const std::string& name) {
  return name.size() > 4 && name.compare(name.size() - 4, 4, ".wal") == 0;
}

}

CommitPipeline::CommitPipeline(fs::Fs& fs, const Options& options, Clock& clock,
                               std::string wal_dir, wal::SegmentWriter writer, std::shared_ptr<RetryTable> retries)
    : fs_(fs),
      options_(options),
      clock_(clock),
      wal_dir_(std::move(wal_dir)),
      writer_(std::move(writer)),
      retries_(std::move(retries)),
      index_(options.K, retries_) {}

Result<std::unique_ptr<CommitPipeline>> CommitPipeline::create(fs::Fs& fs, const Options& options,
                                                               Clock& clock) {
  const std::string dir = options.dir.empty() ? "." : options.dir;
  auto names = fs.list(dir);
  if (!names) {
    return std::unexpected(names.error());
  }
  if (std::ranges::any_of(*names, is_wal_name)) {
    return make_error(Code::kAlreadyExists, "WAL segments exist; recovery is not available here");
  }
  auto uuid = fs::random_uuid();
  if (!uuid) {
    return std::unexpected(uuid.error());
  }
  auto writer = wal::SegmentWriter::create(fs, dir, wal::SegmentHeader{*uuid, 1, 1});
  if (!writer) {
    return std::unexpected(writer.error());
  }
  return std::unique_ptr<CommitPipeline>(new CommitPipeline(
      fs, options, clock, dir, std::move(*writer), std::make_shared<RetryTable>()));
}

Result<std::unique_ptr<CommitPipeline>> CommitPipeline::resume(fs::Fs& fs, const Options& options,
                                                               Clock& clock,
                                                               RecoveredStore recovered) {
  const std::string dir = options.dir.empty() ? "." : options.dir;
  auto writer = wal::SegmentWriter::resume(fs, recovered.active_path, recovered.active_header,
                                           recovered.active_end, recovered.next_seq);
  if (!writer) {
    return std::unexpected(writer.error());
  }
  auto retries = std::make_shared<RetryTable>(*recovered.root->retries);
  auto pipeline = std::unique_ptr<CommitPipeline>(new CommitPipeline(
      fs, options, clock, dir + "/wal", std::move(*writer), std::move(retries)));
  auto* raw = pipeline.get();
  pipeline->blob_ = std::make_unique<BlobState>(
      fs, dir, recovered.manifest, std::chrono::milliseconds(options.blob_grace_ms),
      [raw] { return raw->open_.load(); }, [raw] { raw->close_path(); });
  pipeline->blob_->store.publish_snapshot(0, *recovered.root);
  for (const auto& entry : recovered.retries) {
    pipeline->retry_log_.emplace_back(std::get<3>(entry).wal_seq, entry);
  }
  pipeline->index_.restore(std::move(recovered.root));
  pipeline->last_seq_ = recovered.next_seq - 1;
  if (options.metrics) {
    options.metrics->gauge("vesta_write_path_open").set(1);
  }
  return pipeline;
}

CommitPipeline::~CommitPipeline() = default;

void CommitPipeline::close_path() {
  open_.store(false);
  if (options_.metrics) {
    options_.metrics->gauge("vesta_write_path_open").set(0);
  }
}

bool CommitPipeline::needs_blob(const session::Mutation& mutation) const {
  if (!blob_) {
    return false;
  }
  return std::ranges::any_of(mutation.patches, [&](const session::Patch& patch) {
    if (!patch.value) {
      return false;
    }
    const auto* text = std::get_if<std::string>(&patch.value->v);
    return text && text->size() > options_.blob_inline_threshold &&
           text->size() <= options_.limits.max_item_bytes;
  });
}

Status CommitPipeline::externalize(session::Mutation& mutation) {
  if (blob_commit_ == 0) {
    blob_commit_ = blob_->store.begin_commit();
  }
  for (auto& patch : mutation.patches) {
    if (!patch.value) {
      continue;
    }
    const auto* text = std::get_if<std::string>(&patch.value->v);
    if (!text || text->size() <= options_.blob_inline_threshold ||
        text->size() > options_.limits.max_item_bytes) {
      continue;
    }
    auto ref = blob_->store.stage(
        blob_commit_, mutation.tenant,
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(text->data()),
                                   text->size()));
    if (!ref) {
      return ref.error();
    }
    patch.value = session::Item{*ref};
  }
  return {};
}

void CommitPipeline::finish_blob(const Root* published) {
  if (blob_commit_ == 0) {
    return;
  }
  if (published) {
    blob_->store.publish_commit(blob_commit_, writer_.header().first_seq, *published);
  } else {
    blob_->store.abort_commit(blob_commit_);
  }
  blob_commit_ = 0;
}

Status CommitPipeline::snapshot() {
  std::lock_guard lock(run_mu_);
  if (!blob_) {
    return make_status(Code::kUnavailable, "store has no manifest");
  }
  if (!open_.load()) {
    return make_status(Code::kUnavailable, "write path closed");
  }
  const auto root = index_.root();
  const uint64_t cut = root->last_seq;
  const auto gate_open = [this] { return open_.load(); };
  const auto gate_close = [this] { close_path(); };
  if (auto status = rotate_snapshot_boundary(fs_, wal_dir_, writer_, cut, gate_open, gate_close);
      !status.ok()) {
    return status;
  }
  std::vector<Key> tombstones;
  for (const auto& [key, state] : *root->sessions) {
    if (state->versions.empty()) {
      tombstones.push_back(key);
    }
  }
  std::vector<RetryEntry> retries;
  retries.reserve(retry_log_.size());
  for (const auto& entry : retry_log_) {
    retries.push_back(entry.second);
  }
  if (auto status = publish_snapshot(fs_, options_.dir.empty() ? "." : options_.dir, root,
                                     blob_->manifest, tombstones, retries, gate_open, gate_close);
      !status.ok()) {
    return status;
  }
  blob_->store.publish_snapshot(cut, *root);
  if (auto status = reclaim_snapshot_wal(fs_, wal_dir_, cut, cut + 1, gate_open, gate_close);
      !status.ok()) {
    return status;
  }
  return blob_->store.sweep();
}

std::shared_ptr<const Root> CommitPipeline::root() const {
  return index_.root();
}

Result<std::string> CommitPipeline::read_blob(const std::string& tenant,
                                              const std::array<std::byte, 32>& digest,
                                              uint64_t length) {
  if (!blob_) return make_error(Code::kUnavailable, "blob store not open");
  return blob_->store.read(tenant, digest, length);
}

void CommitPipeline::run(std::vector<Submission> items) {
  std::lock_guard lock(run_mu_);
  const int64_t started = clock_.steady_us();
  if (!open_.load()) {
    for (auto& item : items) {
      item.done(make_error(Code::kUnavailable, "write path closed"));
    }
    return;
  }
  size_t next = 0;
  try {
    while (next < items.size() && stage(items[next])) {
      ++next;
    }
    if (open_.load() && !flush()) {
      next = items.size();
    }
  } catch (...) {
    close_path();
    throw;
  }
  for (; next < items.size(); ++next) {
    items[next].done(make_error(Code::kOutcomeUnknown, "write path failed"));
  }
  if (options_.metrics) {
    options_.metrics->histogram("vesta_commit_latency_seconds")
        .observe(static_cast<uint64_t>(std::max<int64_t>(clock_.steady_us() - started, 0)));
  }
}

void CommitPipeline::fail(const Status& status) {
  close_path();
  if (blob_) {
    finish_blob(nullptr);
  }
  auto held = std::move(held_);
  held_.clear();
  inserts_.clear();
  staged_ops_.clear();
  index_.discard();
  appended_ = 0;
  for (auto& entry : held) {
    entry.done(make_error(Code::kOutcomeUnknown, status.msg));
  }
}

void CommitPipeline::reply_error(Submission& item, Status status, bool dependent) {
  if (dependent) {
    held_.push_back(Held{std::move(item.done), std::unexpected(std::move(status))});
  } else {
    item.done(std::unexpected(std::move(status)));
  }
}

bool CommitPipeline::stage(Submission& item) {
  const auto& in = item.mutation;
  const auto op_key = std::make_pair(in.tenant, in.op_id);

  const auto [hit, original] = retries_->lookup(in.tenant, in.op_id, in.request_fingerprint);
  if (hit == Hit::kSame) {
    item.done(*original);
    return true;
  }
  if (hit == Hit::kReused) {
    item.done(make_error(Code::kOpIdReused, "operation id reused with a different request"));
    return true;
  }
  if (const auto staged = staged_ops_.find(op_key); staged != staged_ops_.end()) {
    if (staged->second.fp == in.request_fingerprint) {
      held_.push_back(Held{std::move(item.done), staged->second.result});
    } else {
      held_.push_back(Held{std::move(item.done),
                           make_error(Code::kOpIdReused,
                                      "operation id reused with a different request")});
    }
    return true;
  }

  session::Mutation rewritten;
  const bool externalized = needs_blob(in);
  if (externalized) {
    rewritten = in;
    if (auto status = externalize(rewritten); !status.ok()) {
      fail(status);
      return false;
    }
  }
  const auto& m = externalized ? rewritten : in;
  const Key key{m.tenant, m.session};

  std::optional<session::SessionState> current;
  bool tombstoned = false;
  uint64_t head_version = 0;
  if (const auto found = index_.find(key)) {
    current = *found;
    tombstoned = current->versions.empty();
    if (!tombstoned) {
      head_version = current->versions.back()->version;
    }
  }
  const int64_t now_ms = clock_.now_ms();
  auto applied = session::apply(current, tombstoned, m, now_ms, options_.limits);
  if (!applied) {
    reply_error(item, applied.error(), index_.touched(key));
    return true;
  }
  const bool deleting = m.kind == session::Mutation::Kind::kDelete;
  const uint64_t version = deleting ? head_version + 1 : applied->versions.back()->version;

  const uint64_t seq = writer_.next_seq();
  const session::MutationResult result{version, seq};
  const auto payload = session::encode_wal_payload(m, result, now_ms);
  wal::RecordHeader header;
  header.epoch = writer_.header().epoch;
  header.seq = seq;
  header.op_id = m.op_id;
  const auto encoded = wal::encode_record(header, payload);
  if (encoded.size() > options_.limits.max_record_bytes) {
    reply_error(item, make_status(Code::kLimitExceeded, "record exceeds max_record_bytes"),
                index_.touched(key));
    return true;
  }

  if (writer_.bytes() > wal::kSegHeaderLen &&
      writer_.bytes() + encoded.size() > options_.segment_max_bytes && !rotate()) {
    return false;
  }
  if (auto status = writer_.append(encoded); !status.ok()) {
    fail(status);
    return false;
  }

  index_.stage(key, std::move(*applied), deleting);
  staged_ops_[op_key] = StagedOp{m.request_fingerprint, result};
  inserts_.push_back(RetryInsert{m.tenant, m.op_id, m.request_fingerprint, result, seq});
  held_.push_back(Held{std::move(item.done), result});
  last_seq_ = seq;
  ++appended_;
  return true;
}

bool CommitPipeline::rotate() {
  if (!flush()) {
    return false;
  }
  if (auto status = writer_.seal(); !status.ok()) {
    fail(status);
    return false;
  }
  wal::SegmentHeader header = writer_.header();
  header.first_seq = writer_.next_seq();
  auto successor = wal::SegmentWriter::create(fs_, wal_dir_, header);
  if (!successor) {
    fail(successor.error());
    return false;
  }
  writer_ = std::move(*successor);
  return true;
}

bool CommitPipeline::flush() {
  if (appended_ == 0 && held_.empty()) {
    return true;
  }
  if (appended_ > 0) {
    if (options_.hooks.after_append) {
      options_.hooks.after_append();
    }
#if !VESTA_TEST_OMIT_SYNC
    if (auto status = writer_.sync(); !status.ok()) {
      fail(status);
      return false;
    }
#endif
    if (options_.hooks.after_sync) {
      options_.hooks.after_sync();
    }
    for (const auto& entry : inserts_) {
      retries_->insert(entry.tenant, entry.op_id, entry.fp, entry.result, entry.seq);
      retry_log_.emplace_back(entry.seq,
                              RetryEntry{entry.tenant, entry.op_id, entry.fp, entry.result});
    }
    const uint64_t horizon = std::max<uint64_t>(options_.retry_horizon_R, 1);
    if (last_seq_ >= horizon) {
      retries_->expire_through(last_seq_ - horizon);
      while (!retry_log_.empty() && retry_log_.front().first <= last_seq_ - horizon) {
        retry_log_.pop_front();
      }
    }
    const auto published = index_.publish(retries_, last_seq_);
    if (blob_) {
      finish_blob(published.get());
    }
    if (options_.metrics) {
      options_.metrics->histogram("vesta_fsync_batch_records").observe(appended_);
    }
    if (options_.hooks.after_publish) {
      options_.hooks.after_publish();
    }
  }
  if (blob_) {
    finish_blob(nullptr);
  }
  auto held = std::move(held_);
  held_.clear();
  inserts_.clear();
  staged_ops_.clear();
  appended_ = 0;
  if (options_.hooks.before_reply) {
    options_.hooks.before_reply();
  }
  for (auto& entry : held) {
    entry.done(std::move(entry.value));
  }
  return true;
}

}
