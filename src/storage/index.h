// index: copy-on-write session map with K-pruning and root publication
#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <set>

#include "vesta/storage/root.h"

namespace vesta::storage {

class Index {
 public:
  Index(uint32_t keep_last, std::shared_ptr<const RetryTable> retries);

  [[nodiscard]] std::shared_ptr<const Root> root() const;
  [[nodiscard]] std::shared_ptr<const session::SessionState> find(const Key& key) const;
  [[nodiscard]] bool touched(const Key& key) const { return touched_.contains(key); }
  [[nodiscard]] bool dirty() const { return view_ != nullptr; }

  void stage(const Key& key, session::SessionState state, bool deleting);
  std::shared_ptr<const Root> publish(std::shared_ptr<const RetryTable> retries,
                                      uint64_t last_seq);
  void discard();
  void restore(std::shared_ptr<const Root> root);

 private:
  uint32_t keep_last_;
  mutable std::mutex mu_;
  std::shared_ptr<const Root> root_;
  std::shared_ptr<SessionMap> view_;
  std::set<Key> touched_;
};

}
