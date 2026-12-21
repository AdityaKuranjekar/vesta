// index: copy-on-write session map with K-pruning and root publication
// SPEC: spec.md#version-retention
#include "index.h"

#include <algorithm>
#include <utility>

namespace vesta::storage {

Index::Index(uint32_t keep_last, std::shared_ptr<const RetryTable> retries)
    : keep_last_(std::max<uint32_t>(keep_last, 1)),
      root_(std::make_shared<const Root>(Root{std::make_shared<const SessionMap>(), std::move(retries), 0})) {}

std::shared_ptr<const Root> Index::root() const {
  std::lock_guard lock(mu_);
  return root_;
}

std::shared_ptr<const session::SessionState> Index::find(const Key& key) const {
  const SessionMap& map = view_ ? *view_ : *root_->sessions;
  if (const auto found = map.find(key); found != map.end()) {
    return found->second;
  }
  return nullptr;
}

void Index::stage(const Key& key, session::SessionState state, bool deleting) {
  if (!view_) {
    view_ = std::make_shared<SessionMap>(*root_->sessions);
  }
  if (!deleting) {
    state = session::prune(std::move(state), keep_last_);
  }
  (*view_)[key] = std::make_shared<const session::SessionState>(std::move(state));
  touched_.insert(key);
}

std::shared_ptr<const Root> Index::publish(std::shared_ptr<const RetryTable> retries,
                                           uint64_t last_seq) {
  auto sessions = view_ ? std::shared_ptr<const SessionMap>(std::move(view_)) : root_->sessions;
  auto published = std::make_shared<const Root>(Root{std::move(sessions), std::move(retries), last_seq});
  {
    std::lock_guard lock(mu_);
    root_ = published;
  }
  discard();
  return published;
}

void Index::restore(std::shared_ptr<const Root> root) {
  std::lock_guard lock(mu_);
  root_ = std::move(root);
}

void Index::discard() {
  view_.reset();
  touched_.clear();
}

}
