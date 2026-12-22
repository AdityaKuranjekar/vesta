// wal_format: byte-level WAL segment and record codec
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "vesta/common/status.h"

namespace vesta::wal {

inline constexpr std::array<char, 8> kSegMagic{'V', 'E', 'S', 'T', 'A', 'W', 'A', 'L'};
inline constexpr std::array<char, 4> kRecMagic{'V', 'R', 'E', 'C'};
inline constexpr uint16_t kVersion = 1;
inline constexpr uint16_t kSegHeaderLen = 48;
inline constexpr uint16_t kRecKindMutation = 1;
inline constexpr size_t kRecHeaderLen = 48;
inline constexpr size_t kRecOverhead = 52;
inline constexpr size_t kStoreUuidBytes = 16;
inline constexpr size_t kRecordOpIdBytes = 16;

struct SegmentHeader {
  std::array<std::byte, kStoreUuidBytes> store_uuid{};
  uint64_t first_seq = 1;
  uint64_t epoch = 1;
};

struct RecordHeader {
  uint16_t kind = kRecKindMutation;
  uint32_t total_size = 0;
  uint64_t epoch = 1;
  uint64_t seq = 0;
  std::array<std::byte, kRecordOpIdBytes> op_id{};
};

[[nodiscard]] std::array<std::byte, kSegHeaderLen> encode_segment_header(
    const SegmentHeader& header);
[[nodiscard]] Result<SegmentHeader> decode_segment_header(std::span<const std::byte> bytes);
[[nodiscard]] std::vector<std::byte> encode_record(const RecordHeader& header,
                                                   std::string_view json_payload);

enum class DecodeOutcome : uint8_t { kOk, kNeedMore, kCorrupt };

struct RecordPosition {
  uint64_t epoch;
  uint64_t seq;
};

struct Decoded {
  DecodeOutcome outcome = DecodeOutcome::kCorrupt;
  RecordHeader hdr;
  std::string_view payload;
  size_t consumed = 0;
};

[[nodiscard]] Decoded decode_record(std::span<const std::byte> buf, bool at_eof,
                                    uint32_t max_record,
                                    std::optional<RecordPosition> expected = std::nullopt);
[[nodiscard]] uint32_t crc32c(std::span<const std::byte> data);

}  // namespace vesta::wal
