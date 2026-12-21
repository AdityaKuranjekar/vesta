// commit_pipeline: retry check, apply, encode, append, sync, publish and complete
// SPEC: spec.md#group-commit
#include "commit_pipeline.h"

#include <algorithm>
#include <utility>

namespace vesta::storage {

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
  pipeline->index_.restore(std::move(recovered.root));
  pipeline->last_seq_ = recovered.next_seq - 1;
  return pipeline;
}

std::shared_ptr<const Root> CommitPipeline::root() const {
  return index_.root();
}

void CommitPipeline::run(std::vector<Submission> items) {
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
    open_.store(false);
    throw;
  }
  for (; next < items.size(); ++next) {
    items[next].done(make_error(Code::kOutcomeUnknown, "write path failed"));
  }
}

void CommitPipeline::fail(const Status& status) {
  open_.store(false);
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
  const auto& m = item.mutation;
  const Key key{m.tenant, m.session};
  const auto op_key = std::make_pair(m.tenant, m.op_id);

  const auto [hit, original] = retries_->lookup(m.tenant, m.op_id, m.request_fingerprint);
  if (hit == Hit::kSame) {
    item.done(*original);
    return true;
  }
  if (hit == Hit::kReused) {
    item.done(make_error(Code::kOpIdReused, "operation id reused with a different request"));
    return true;
  }
  if (const auto staged = staged_ops_.find(op_key); staged != staged_ops_.end()) {
    if (staged->second.fp == m.request_fingerprint) {
      held_.push_back(Held{std::move(item.done), staged->second.result});
    } else {
      held_.push_back(Held{std::move(item.done),
                           make_error(Code::kOpIdReused,
                                      "operation id reused with a different request")});
    }
    return true;
  }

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
    }
    const uint64_t horizon = std::max<uint64_t>(options_.retry_horizon_R, 1);
    if (last_seq_ >= horizon) {
      retries_->expire_through(last_seq_ - horizon);
    }
    index_.publish(retries_, last_seq_);
    if (options_.hooks.after_publish) {
      options_.hooks.after_publish();
    }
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
