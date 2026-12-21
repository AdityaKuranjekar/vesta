// commit_pipeline: retry check, apply, encode, append, sync, publish and complete
#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#include "index.h"
#include "recovery.h"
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
  [[nodiscard]] static Result<std::unique_ptr<CommitPipeline>> create(fs::Fs& fs,
                                                                      const Options& options,
                                                                      Clock& clock);

  [[nodiscard]] static Result<std::unique_ptr<CommitPipeline>> resume(fs::Fs& fs,
                                                                      const Options& options,
                                                                      Clock& clock,
                                                                      RecoveredStore recovered);

  void run(std::vector<Submission> items);
  [[nodiscard]] bool write_path_open() const { return open_.load(); }
  [[nodiscard]] std::shared_ptr<const Root> root() const;

 private:
  struct Held {
    Completion done;
    Result<session::MutationResult> value;
  };
  struct StagedOp {
    Fingerprint fp;
    session::MutationResult result;
  };
  struct RetryInsert {
    std::string tenant;
    OpId op_id;
    Fingerprint fp;
    session::MutationResult result;
    uint64_t seq;
  };

  CommitPipeline(fs::Fs& fs, const Options& options, Clock& clock, std::string wal_dir, wal::SegmentWriter writer,
                 std::shared_ptr<RetryTable> retries);

  [[nodiscard]] bool stage(Submission& item);
  [[nodiscard]] bool flush();
  [[nodiscard]] bool rotate();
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

  std::map<std::pair<std::string, OpId>, StagedOp> staged_ops_;
  std::vector<RetryInsert> inserts_;
  std::vector<Held> held_;
  uint64_t appended_ = 0;
  uint64_t last_seq_ = 0;
};

}
