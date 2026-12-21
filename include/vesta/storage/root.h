// root: immutable published view swapped under a mutex
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "vesta/session/model.h"
#include "vesta/storage/retry_table.h"

namespace vesta::storage {

using Key = std::pair<std::string, std::string>;
using SessionMap = std::map<Key, std::shared_ptr<const session::SessionState>>;

struct Root {
  std::shared_ptr<const SessionMap> sessions;
  std::shared_ptr<const RetryTable> retries;
  uint64_t last_seq = 0;
};

}  // namespace vesta::storage
