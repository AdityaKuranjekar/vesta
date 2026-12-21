// commit_pipeline: retry check, apply, encode, append, sync, publish and complete
#pragma once

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <tuple>
#include <vector>

#include "index.h"
#include "recovery.h"
#include "vesta/metrics/metrics.h"
#include "vesta/storage/engine.h"
#include "vesta/storage/root.h"
#include "vesta/wal/segment_writer.h"

namespace vesta::storage {

struct Submission {
  session::Mutation mutation;
  Completion done;
};

class CommitPipeline {
 public:
  CommitPipeline(const CommitPipeline&) = delete;
  CommitPipeline& operator=(const CommitPipeline&) = delete;
  CommitPipeline(CommitPipeline&&) = delete;
  CommitPipeline& operator=(CommitPipeline&&) = delete;
  [[nodiscard]] static Result<std::unique_ptr<CommitPipeline>> create(fs::Fs& fs,
                                                                      const Options& options,
                                                                      Clock& clock);

  [[nodiscard]] static Result<std::unique_ptr<CommitPipeline>> resume(fs::Fs& fs,
                                                                      const Options& options,
                                                                      Clock& clock,
                                                                      RecoveredStore recovered);

  ~CommitPipeline();

  void run(std::vector<Submission> items);
  [[nodiscard]] Status snapshot();
  [[nodiscard]] bool write_path_open() const { return open_.load(); }
  [[nodiscard]] std::shared_ptr<const Root> root() const;
  [[nodiscard]] Result<std::string> read_blob(const std::string& tenant,
                                              const std::array<std::byte, 32>& digest,
                                              uint64_t length);

 private:
  struct BlobState;
  using RetryEntry = std::tuple<std::string, OpId, Fingerprint, session::MutationResult>;

  struct Held {
    Completion done;
    Result<session::MutationResult> value;
  };
  struct StagedOp {
    Fingerprint fp{};
    session::MutationResult result;
  };
  struct RetryInsert {
    std::string tenant;
    OpId op_id;
    Fingerprint fp{};
    session::MutationResult result;
    uint64_t seq;
  };

  CommitPipeline(fs::Fs& fs, const Options& options, Clock& clock, std::string wal_dir, wal::SegmentWriter writer,
                 std::shared_ptr<RetryTable> retries);

  [[nodiscard]] bool stage(Submission& item);
  [[nodiscard]] bool flush();
  [[nodiscard]] bool rotate();
  [[nodiscard]] bool needs_blob(const session::Mutation& mutation) const;
  [[nodiscard]] Status externalize(session::Mutation& mutation);
  void finish_blob(const Root* published);
  void close_path();
  void fail(const Status& status);
  void reply_error(Submission& item, Status status, bool dependent);

  fs::Fs& fs_;
  const Options& options_;
  Clock& clock_;
  std::string wal_dir_;
  wal::SegmentWriter writer_;
  std::shared_ptr<RetryTable> retries_;
  Index index_;
  std::atomic<bool> open_{true};
  std::mutex run_mu_;
  std::unique_ptr<BlobState> blob_;
  uint64_t blob_commit_ = 0;
  std::deque<std::pair<uint64_t, RetryEntry>> retry_log_;

  std::map<std::pair<std::string, OpId>, StagedOp> staged_ops_;
  std::vector<RetryInsert> inserts_;
  std::vector<Held> held_;
  uint64_t appended_ = 0;
  uint64_t last_seq_ = 0;
};

}
