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

}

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
    const std::string& tenant, const OpId& op_id, const Fingerprint& fingerprint) const {
  std::shared_lock lock(impl_->mu);
  const auto found = impl_->entries.find(RetryKey{.tenant = tenant, .op_id = op_id});
  if (found == impl_->entries.end()) {
    return {Hit::kMiss, std::nullopt};
  }
  if (found->second.fp == fingerprint) {
    return {Hit::kSame, found->second.result};
  }
  return {Hit::kReused, std::nullopt};
}

void RetryTable::insert(const std::string& tenant, const OpId& op_id,
                        const Fingerprint& fingerprint, const session::MutationResult& result,
                        uint64_t seq) {
  std::vector<std::function<void(Result<session::MutationResult>)>> waiters;
  {
    std::unique_lock lock(impl_->mu);
    RetryKey key{.tenant = tenant, .op_id = op_id};
    if (auto found = impl_->entries.find(key); found != impl_->entries.end()) {
      impl_->by_seq.erase(SeqEntry{.seq = found->second.seq, .key = key});
      found->second = RetryEntry{.fp = fingerprint, .result = result, .seq = seq};
    } else {
      impl_->entries.emplace(key, RetryEntry{.fp = fingerprint, .result = result, .seq = seq});
    }
    impl_->by_seq.insert(SeqEntry{.seq = seq, .key = std::move(key)});
    impl_->by_op_id[op_id][tenant] = result;

    if (auto waiting = impl_->pending.find(op_id); waiting != impl_->pending.end()) {
      waiters = std::move(waiting->second);
      impl_->pending.erase(waiting);
    }
  }
  for (auto& waiter : waiters) {
    if (waiter) {
      waiter(result);
    }
  }
}

void RetryTable::join_pending(const OpId& op_id,
                              std::function<void(Result<session::MutationResult>)> callback) {
  std::optional<session::MutationResult> committed;
  {
    std::unique_lock lock(impl_->mu);
    const auto found = impl_->by_op_id.find(op_id);
    if (found == impl_->by_op_id.end() || found->second.empty()) {
      if (callback) {
        impl_->pending[op_id].push_back(std::move(callback));
      }
      return;
    }
    committed = found->second.begin()->second;
  }
  if (callback) {
    callback(*committed);
  }
}

void RetryTable::expire_through(uint64_t seq) {
  std::unique_lock lock(impl_->mu);
  auto found = impl_->by_seq.begin();
  while (found != impl_->by_seq.end() && found->seq <= seq) {
    impl_->entries.erase(found->key);
    if (auto by_op = impl_->by_op_id.find(found->key.op_id); by_op != impl_->by_op_id.end()) {
      by_op->second.erase(found->key.tenant);
      if (by_op->second.empty()) {
        impl_->by_op_id.erase(by_op);
      }
    }
    found = impl_->by_seq.erase(found);
  }
}

size_t RetryTable::size() const {
  std::shared_lock lock(impl_->mu);
  return impl_->entries.size();
}

}
