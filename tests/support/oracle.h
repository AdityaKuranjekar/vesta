// oracle: crash-recovery durability oracle for acknowledged and in-flight ops
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace vesta::test {

using OpId = std::array<std::byte, 16>;

struct OpOutcome {
  uint64_t version = 0;
  uint64_t seq = 0;
  bool operator==(const OpOutcome&) const = default;
};

struct RecoveredOp {
  OpId op_id{};
  uint64_t version = 0;
  uint64_t seq = 0;
};

struct CheckResult {
  bool ok = true;
  std::string message;
  explicit operator bool() const { return ok; }
};

class Oracle {
 public:
  void inflight(const OpId& op_id);
  void ack(const OpId& op_id, uint64_t version, uint64_t seq);
  void clear();

  [[nodiscard]] CheckResult check(const std::vector<RecoveredOp>& recovered,
                                  uint64_t first_seq = 1) const;

  [[nodiscard]] static std::string format_op_id(const OpId& op_id);

 private:
  std::map<OpId, OpOutcome> acked_;
  std::set<OpId> inflight_;
};

}  // namespace vesta::test
