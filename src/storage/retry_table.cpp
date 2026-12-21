// retry_table: idempotency index keyed by tenant and operation id
#include "vesta/storage/retry_table.h"

#include <map>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <utility>
#include <vector>

namespace vesta::storage {

namespace {

struct RetryKey {
  std::string tenant;
  OpId op_id{};
  auto operator<=>(const RetryKey&) const = default;
};

struct RetryEntry {
  Fingerprint fp{};
  session::MutationResult result{};
  uint64_t seq = 0;
};

struct SeqEntry {
  uint64_t seq = 0;
  RetryKey key;
  auto operator<=>(const SeqEntry&) const = default;
};

}  // namespace

struct RetryTable::Impl {
  mutable std::shared_mutex mu;
  std::map<RetryKey, RetryEntry> entries;
  std::set<SeqEntry> by_seq;
  std::map<OpId, std::map<std::string, session::MutationResult>> by_op_id;
  std::map<OpId, std::vector<std::function<void(Result<session::MutationResult>)>>> pending;
};

RetryTable::RetryTable() : impl_(std::make_unique<Impl>()) {}

RetryTable::RetryTable(const RetryTable& other) : impl_(std::make_unique<Impl>()) {
  if (other.impl_) {
    std::shared_lock lock(other.impl_->mu);
    impl_->entries = other.impl_->entries;
    impl_->by_seq = other.impl_->by_seq;
    impl_->by_op_id = other.impl_->by_op_id;
  }
}

RetryTable& RetryTable::operator=(const RetryTable& other) {
  if (this != &other) {
    RetryTable copy(other);
    std::swap(impl_, copy.impl_);
  }
  return *this;
}

RetryTable::RetryTable(RetryTable&&) noexcept = default;
RetryTable& RetryTable::operator=(RetryTable&&) noexcept = default;
RetryTable::~RetryTable() = default;

std::pair<Hit, std::optional<session::MutationResult>> RetryTable::lookup(
    const std::string& tenant, const OpId& op_id, const Fingerprint& fp) const {
  std::shared_lock lock(impl_->mu);
  const auto it = impl_->entries.find(RetryKey{tenant, op_id});
  if (it == impl_->entries.end()) {
    return {Hit::kMiss, std::nullopt};
  }
  if (it->second.fp == fp) {
    return {Hit::kSame, it->second.result};
  }
  return {Hit::kReused, std::nullopt};
}

void RetryTable::insert(const std::string& tenant, const OpId& op_id, const Fingerprint& fp,
                        const session::MutationResult& result, uint64_t seq) {
  std::vector<std::function<void(Result<session::MutationResult>)>> waiters;
  {
    std::unique_lock lock(impl_->mu);
    RetryKey key{tenant, op_id};
    if (auto it = impl_->entries.find(key); it != impl_->entries.end()) {
      impl_->by_seq.erase(SeqEntry{it->second.seq, key});
      it->second = RetryEntry{fp, result, seq};
    } else {
      impl_->entries.emplace(key, RetryEntry{fp, result, seq});
    }
    impl_->by_seq.insert(SeqEntry{seq, std::move(key)});
    impl_->by_op_id[op_id][tenant] = result;

    if (auto pit = impl_->pending.find(op_id); pit != impl_->pending.end()) {
      waiters = std::move(pit->second);
      impl_->pending.erase(pit);
    }
  }
  for (auto& cb : waiters) {
    if (cb) {
      cb(result);
    }
  }
}

void RetryTable::join_pending(const OpId& op_id,
                              std::function<void(Result<session::MutationResult>)> callback) {
  std::optional<session::MutationResult> committed;
  {
    std::unique_lock lock(impl_->mu);
    if (auto it = impl_->by_op_id.find(op_id); it != impl_->by_op_id.end() && !it->second.empty()) {
      committed = it->second.begin()->second;
    } else if (callback) {
      impl_->pending[op_id].push_back(std::move(callback));
    }
  }
  if (committed.has_value() && callback) {
    callback(*committed);
  }
}

void RetryTable::expire_through(uint64_t seq) {
  std::unique_lock lock(impl_->mu);
  auto it = impl_->by_seq.begin();
  while (it != impl_->by_seq.end() && it->seq <= seq) {
    impl_->entries.erase(it->key);
    if (auto oit = impl_->by_op_id.find(it->key.op_id); oit != impl_->by_op_id.end()) {
      oit->second.erase(it->key.tenant);
      if (oit->second.empty()) {
        impl_->by_op_id.erase(oit);
      }
    }
    it = impl_->by_seq.erase(it);
  }
}

size_t RetryTable::size() const {
  std::shared_lock lock(impl_->mu);
  return impl_->entries.size();
}

}  // namespace vesta::storage
