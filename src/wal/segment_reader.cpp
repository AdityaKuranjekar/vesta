// segment_reader: stub until T056
#include "vesta/wal/segment_reader.h"

namespace vesta::wal {

Result<ReplayResult> for_each_record(fs::Fs&, const std::string&, uint64_t, uint64_t,
                                     const std::array<std::byte, 16>&, const RecordVisitor&) {
  unimplemented("for_each_record");
}

Result<ReplayResult> read_segments(fs::Fs&, const std::string&, uint64_t, uint64_t,
                                   const std::array<std::byte, 16>&) {
  unimplemented("read_segments");
}

}  // namespace vesta::wal
