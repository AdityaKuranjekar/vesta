// ref_model: map-based oracle for session replay
#pragma once

#include "vesta/session/model.h"

namespace vesta::test {

struct RefModel {
  std::map<uint64_t, session::Version> versions;
  std::map<std::string, uint64_t> checkpoints;
  bool tombstoned = false;

  Code replay(const session::Mutation& mutation, int64_t now_ms);
  void retain(uint32_t keep_last);
};

}
