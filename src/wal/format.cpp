// wal_format: stub until T052
#include "vesta/wal/format.h"

namespace vesta::wal {

std::array<std::byte, 48> encode_segment_header(const SegmentHeader&) {
  unimplemented("encode_segment_header");
}
Result<SegmentHeader> decode_segment_header(std::span<const std::byte>) {
  unimplemented("decode_segment_header");
}
std::vector<std::byte> encode_record(const RecordHeader&, std::string_view) {
  unimplemented("encode_record");
}
Decoded decode_record(std::span<const std::byte>, bool, uint32_t) {
  unimplemented("decode_record");
}

}  // namespace vesta::wal
