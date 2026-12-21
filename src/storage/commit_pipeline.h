// commit_pipeline: retry check, apply, encode, append, sync, publish and complete
#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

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

  CommitPipeline(fs::Fs& fs, const Options& options, Clock& clock, wal::SegmentWriter writer,
                 std::shared_ptr<RetryTable> retries);

  [[nodiscard]] bool stage(Submission& item);
  [[nodiscard]] bool flush();
  [[nodiscard]] bool rotate();
  void fail(const Status& status);
  void reply_error(Submission& item, Status status, bool dependent);
  void ensure_view();

  fs::Fs& fs_;
  const Options& options_;
  Clock& clock_;
  wal::SegmentWriter writer_;
  std::shared_ptr<RetryTable> retries_;
  mutable std::mutex publish_mu_;
  std::shared_ptr<const Root> root_;
  std::atomic<bool> open_{true};

  std::shared_ptr<SessionMap> view_;
  std::set<Key> touched_;
  std::map<std::pair<std::string, OpId>, StagedOp> staged_ops_;
  std::vector<RetryInsert> inserts_;
  std::vector<Held> held_;
  uint64_t appended_ = 0;
  uint64_t last_seq_ = 0;
};

}
