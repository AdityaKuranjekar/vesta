// segment_reader: replay of WAL segments with torn-tail detection
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "vesta/fs/fs.h"
#include "vesta/wal/format.h"

namespace vesta::wal {

struct ReplayItem {
  RecordHeader hdr;
  std::string payload;
};

struct ReplayResult {
  std::vector<ReplayItem> items;
  uint64_t truncate_at = 0;
  bool torn_tail = false;
  bool truncate_file = false;
  std::string active_path;
  uint64_t active_first_seq = 0;
};

using RecordVisitor = std::function<Status(const RecordHeader&, std::string_view payload)>;

[[nodiscard]] Result<ReplayResult> for_each_record(fs::Fs& fs, const std::string& dir,
                                                   uint64_t from_seq, uint64_t expect_epoch,
                                                   const std::array<std::byte, 16>& uuid,
                                                   uint32_t max_record,
                                                   const RecordVisitor& visitor);

[[nodiscard]] Result<ReplayResult> read_segments(fs::Fs& fs, const std::string& dir,
                                                 uint64_t from_seq, uint64_t expect_epoch,
                                                 const std::array<std::byte, 16>& uuid,
                                                 uint32_t max_record);

}  // namespace vesta::wal
