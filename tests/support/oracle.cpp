// oracle: crash-recovery durability oracle implementation
#include "support/oracle.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace vesta::test {

void Oracle::inflight(const OpId& op_id) { inflight_.insert(op_id); }

void Oracle::ack(const OpId& op_id, uint64_t version, uint64_t seq) {
  acked_[op_id] = OpOutcome{version, seq};
  inflight_.insert(op_id);
}

void Oracle::clear() {
  acked_.clear();
  inflight_.clear();
}

std::string Oracle::format_op_id(const OpId& op_id) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(op_id.size() * 2);
  for (std::byte b : op_id) {
    const auto v = static_cast<unsigned char>(b);
    out.push_back(kHex[(v >> 4) & 0x0F]);
    out.push_back(kHex[v & 0x0F]);
  }
  return out;
}

CheckResult Oracle::check(const std::vector<RecoveredOp>& recovered, uint64_t first_seq) const {
  std::map<OpId, OpOutcome> by_id;
  for (const auto& rec : recovered) {
    auto [it, inserted] = by_id.emplace(rec.op_id, OpOutcome{rec.version, rec.seq});
    if (!inserted) {
      std::ostringstream oss;
      oss << "duplicate recovered op_id=" << format_op_id(rec.op_id) << " seq=" << rec.seq;
      return {false, oss.str()};
    }
  }

  for (const auto& [op_id, expected] : acked_) {
    const auto it = by_id.find(op_id);
    if (it == by_id.end()) {
      std::ostringstream oss;
      oss << "acked op missing: op_id=" << format_op_id(op_id)
          << " expected(version=" << expected.version << ", seq=" << expected.seq << ")";
      return {false, oss.str()};
    }
    if (it->second != expected) {
      std::ostringstream oss;
      oss << "acked op mismatch: op_id=" << format_op_id(op_id)
          << " expected(version=" << expected.version << ", seq=" << expected.seq
          << ") actual(version=" << it->second.version << ", seq=" << it->second.seq << ")";
      return {false, oss.str()};
    }
  }

  for (const auto& rec : recovered) {
    if (!acked_.contains(rec.op_id) && !inflight_.contains(rec.op_id)) {
      std::ostringstream oss;
      oss << "unexpected extra op not inflight: op_id=" << format_op_id(rec.op_id)
          << " version=" << rec.version << " seq=" << rec.seq;
      return {false, oss.str()};
    }
  }

  std::vector<const RecoveredOp*> by_seq;
  by_seq.reserve(recovered.size());
  for (const auto& rec : recovered) {
    by_seq.push_back(&rec);
  }
  std::sort(by_seq.begin(), by_seq.end(),
            [](const RecoveredOp* a, const RecoveredOp* b) { return a->seq < b->seq; });

  for (size_t i = 0; i < by_seq.size(); ++i) {
    const uint64_t expected_seq = first_seq + static_cast<uint64_t>(i);
    if (by_seq[i]->seq != expected_seq) {
      std::ostringstream oss;
      oss << "non-prefix seq: expected seq=" << expected_seq << " got seq=" << by_seq[i]->seq
          << " op_id=" << format_op_id(by_seq[i]->op_id);
      return {false, oss.str()};
    }
  }

  return {true, {}};
}

}  // namespace vesta::test
