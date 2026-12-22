// wal_format: byte-level WAL v1 segment header and record codec
// SPEC: spec.md#wal-format-v1
#include "vesta/wal/format.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>

namespace vesta::wal {

namespace {

constexpr unsigned kBitsPerByte = 8U;
constexpr unsigned kByteMask = 0xFFU;
constexpr size_t kU32Bytes = 4;
constexpr size_t kU64Bytes = 8;
constexpr size_t kTrailerCrcLen = 4;

constexpr size_t kSegVersionOff = 8;
constexpr size_t kSegHeaderLenOff = 10;
constexpr size_t kSegUuidOff = 12;
constexpr size_t kSegFirstSeqOff = 28;
constexpr size_t kSegEpochOff = 36;
constexpr size_t kSegCrcOff = 44;

constexpr size_t kRecVersionOff = 4;
constexpr size_t kRecVersionHiOff = 5;
constexpr size_t kRecKindOff = 6;
constexpr size_t kRecKindHiOff = 7;
constexpr size_t kRecTotalSizeOff = 8;
constexpr size_t kRecEpochOff = 12;
constexpr size_t kRecSeqOff = 20;
constexpr size_t kRecOpIdOff = 28;
constexpr size_t kRecCrcOff = 44;

constexpr size_t kRecPrefixVersionLo = 5;
constexpr size_t kRecPrefixVersionHi = 6;
constexpr size_t kRecPrefixKindLo = 7;
constexpr size_t kRecPrefixKindHi = 8;
constexpr size_t kRecPrefixTotalSize = 12;
constexpr size_t kRecPrefixEpoch = 20;
constexpr size_t kRecPrefixSeq = 28;

void put_u16_le(std::span<std::byte> out, size_t off, uint16_t value) {
  out[off] = static_cast<std::byte>(value & kByteMask);
  out[off + 1] = static_cast<std::byte>((value >> kBitsPerByte) & kByteMask);
}

void put_u32_le(std::span<std::byte> out, size_t off, uint32_t value) {
  for (size_t idx = 0; idx < kU32Bytes; ++idx) {
    out[off + idx] = static_cast<std::byte>((value >> (kBitsPerByte * idx)) & kByteMask);
  }
}

void put_u64_le(std::span<std::byte> out, size_t off, uint64_t value) {
  for (size_t idx = 0; idx < kU64Bytes; ++idx) {
    out[off + idx] = static_cast<std::byte>((value >> (kBitsPerByte * idx)) & kByteMask);
  }
}

uint16_t get_u16_le(std::span<const std::byte> src, size_t off) {
  const auto low = std::to_integer<uint16_t>(src[off]);
  const auto high = std::to_integer<uint16_t>(src[off + 1]);
  return static_cast<uint16_t>(low | static_cast<uint16_t>(high << kBitsPerByte));
}

uint32_t get_u32_le(std::span<const std::byte> src, size_t off) {
  uint32_t value = 0;
  for (size_t idx = 0; idx < kU32Bytes; ++idx) {
    value |=
        static_cast<uint32_t>(std::to_integer<uint32_t>(src[off + idx]) << (kBitsPerByte * idx));
  }
  return value;
}

uint64_t get_u64_le(std::span<const std::byte> src, size_t off) {
  uint64_t value = 0;
  for (size_t idx = 0; idx < kU64Bytes; ++idx) {
    value |=
        static_cast<uint64_t>(std::to_integer<uint64_t>(src[off + idx]) << (kBitsPerByte * idx));
  }
  return value;
}

void write_magic(std::span<std::byte> dst, std::span<const char> magic) {
  for (size_t idx = 0; idx < magic.size(); ++idx) {
    dst[idx] = static_cast<std::byte>(static_cast<unsigned char>(magic[idx]));
  }
}

bool matches_magic(std::span<const std::byte> src, std::span<const char> magic) {
  if (src.size() < magic.size()) {
    return false;
  }
  for (size_t idx = 0; idx < magic.size(); ++idx) {
    if (src[idx] != static_cast<std::byte>(static_cast<unsigned char>(magic[idx]))) {
      return false;
    }
  }
  return true;
}

bool matches_u64_prefix(std::span<const std::byte> buf, uint64_t value) {
  std::array<std::byte, kU64Bytes> field{};
  put_u64_le(field, 0, value);
  const size_t count = std::min(buf.size(), field.size());
  return std::ranges::equal(buf.first(count), std::span(field).first(count));
}

bool valid_record_size_prefix(std::span<const std::byte> buf, uint32_t max_record) {
  if (max_record < kRecOverhead) {
    return false;
  }
  if (buf.size() >= kRecPrefixTotalSize) {
    const uint32_t total_size = get_u32_le(buf, kRecTotalSizeOff);
    return total_size >= kRecOverhead && total_size <= max_record;
  }
  if (buf.size() <= kRecTotalSizeOff) {
    return true;
  }
  std::array<std::byte, kU32Bytes> field{};
  const auto prefix = buf.subspan(kRecTotalSizeOff);
  std::ranges::copy(prefix, field.begin());
  uint32_t min_size = get_u32_le(field, 0);
  if (min_size < kRecOverhead) {
    min_size += uint32_t{1} << (prefix.size() * kBitsPerByte);
  }
  return min_size <= max_record;
}

bool is_valid_short_record_prefix(std::span<const std::byte> buf, uint32_t max_record,
                                  std::optional<RecordPosition> expected) {
  const std::span<const char> magic(kRecMagic);
  const size_t magic_len = std::min(buf.size(), magic.size());
  for (size_t idx = 0; idx < magic_len; ++idx) {
    if (buf[idx] != static_cast<std::byte>(static_cast<unsigned char>(magic[idx]))) {
      return false;
    }
  }
  if (buf.size() >= kRecPrefixVersionLo &&
      buf[kRecVersionOff] != static_cast<std::byte>(kVersion & kByteMask)) {
    return false;
  }
  if (buf.size() >= kRecPrefixVersionHi &&
      buf[kRecVersionHiOff] != static_cast<std::byte>((kVersion >> kBitsPerByte) & kByteMask)) {
    return false;
  }
  if (buf.size() >= kRecPrefixKindLo &&
      buf[kRecKindOff] != static_cast<std::byte>(kRecKindMutation & kByteMask)) {
    return false;
  }
  if (buf.size() >= kRecPrefixKindHi &&
      buf[kRecKindHiOff] !=
          static_cast<std::byte>((kRecKindMutation >> kBitsPerByte) & kByteMask)) {
    return false;
  }
  if (!valid_record_size_prefix(buf, max_record)) {
    return false;
  }
  if (buf.size() >= kRecPrefixEpoch && get_u64_le(buf, kRecEpochOff) == 0) {
    return false;
  }
  if (buf.size() >= kRecPrefixSeq) {
    const uint64_t seq = get_u64_le(buf, kRecSeqOff);
    if (seq == 0 || seq == std::numeric_limits<uint64_t>::max()) {
      return false;
    }
  }
  if (expected) {
    const auto epoch_prefix = buf.subspan(std::min(buf.size(), kRecEpochOff));
    const auto seq_prefix = buf.subspan(std::min(buf.size(), kRecSeqOff));
    if (!matches_u64_prefix(epoch_prefix, expected->epoch) ||
        !matches_u64_prefix(seq_prefix, expected->seq)) {
      return false;
    }
  }
  if (buf.size() > kRecCrcOff) {
    std::array<std::byte, kU32Bytes> crc{};
    put_u32_le(crc, 0, crc32c(buf.first(kRecCrcOff)));
    const auto prefix = buf.subspan(kRecCrcOff);
    return std::ranges::equal(prefix, std::span(crc).first(prefix.size()));
  }
  return true;
}

Decoded make_outcome(DecodeOutcome outcome) {
  return Decoded{.outcome = outcome, .hdr = {}, .payload = {}, .consumed = 0};
}

}

std::array<std::byte, kSegHeaderLen> encode_segment_header(const SegmentHeader& header) {
  std::array<std::byte, kSegHeaderLen> out{};
  const std::span<std::byte> view(out);
  write_magic(view, kSegMagic);
  put_u16_le(view, kSegVersionOff, kVersion);
  put_u16_le(view, kSegHeaderLenOff, kSegHeaderLen);
  std::ranges::copy(header.store_uuid, out.begin() + static_cast<ptrdiff_t>(kSegUuidOff));
  put_u64_le(view, kSegFirstSeqOff, header.first_seq);
  put_u64_le(view, kSegEpochOff, header.epoch);
  put_u32_le(view, kSegCrcOff, crc32c(std::span<const std::byte>(out.data(), kSegCrcOff)));
  return out;
}

Result<SegmentHeader> decode_segment_header(std::span<const std::byte> bytes) {
  if (bytes.size() < kSegHeaderLen) {
    return make_error(Code::kCorruption, "short segment header");
  }
  if (!matches_magic(bytes, kSegMagic)) {
    return make_error(Code::kCorruption, "bad segment magic");
  }
  if (get_u16_le(bytes, kSegVersionOff) != kVersion) {
    return make_error(Code::kCorruption, "bad segment version");
  }
  if (get_u16_le(bytes, kSegHeaderLenOff) != kSegHeaderLen) {
    return make_error(Code::kCorruption, "bad segment header length");
  }
  if (get_u32_le(bytes, kSegCrcOff) != crc32c(bytes.subspan(0, kSegCrcOff))) {
    return make_error(Code::kCorruption, "bad segment header crc");
  }
  SegmentHeader header;
  std::copy_n(bytes.begin() + static_cast<ptrdiff_t>(kSegUuidOff), header.store_uuid.size(),
              header.store_uuid.begin());
  header.first_seq = get_u64_le(bytes, kSegFirstSeqOff);
  header.epoch = get_u64_le(bytes, kSegEpochOff);
  if (header.first_seq == 0 || header.first_seq == std::numeric_limits<uint64_t>::max()) {
    return make_error(Code::kCorruption, "invalid segment first_seq");
  }
  if (header.epoch == 0) {
    return make_error(Code::kCorruption, "invalid segment epoch");
  }
  return header;
}

std::vector<std::byte> encode_record(const RecordHeader& header, std::string_view json_payload) {
  if (json_payload.size() > std::numeric_limits<uint32_t>::max() - kRecOverhead) {
    throw std::length_error("wal record exceeds uint32_t length");
  }
  const auto total_size = static_cast<uint32_t>(kRecOverhead + json_payload.size());
  std::vector<std::byte> out(total_size);
  const std::span<std::byte> view(out);
  write_magic(view, kRecMagic);
  put_u16_le(view, kRecVersionOff, kVersion);
  put_u16_le(view, kRecKindOff, header.kind);
  put_u32_le(view, kRecTotalSizeOff, total_size);
  put_u64_le(view, kRecEpochOff, header.epoch);
  put_u64_le(view, kRecSeqOff, header.seq);
  std::ranges::copy(header.op_id, out.begin() + static_cast<ptrdiff_t>(kRecOpIdOff));
  put_u32_le(view, kRecCrcOff, crc32c(std::span<const std::byte>(out.data(), kRecCrcOff)));
  for (size_t idx = 0; idx < json_payload.size(); ++idx) {
    view[kRecHeaderLen + idx] =
        static_cast<std::byte>(static_cast<unsigned char>(json_payload[idx]));
  }
  const size_t trailer_off = total_size - kTrailerCrcLen;
  put_u32_le(view, trailer_off, crc32c(std::span<const std::byte>(out.data(), trailer_off)));
  return out;
}

Decoded decode_record(std::span<const std::byte> buf, bool at_eof, uint32_t max_record,
                      std::optional<RecordPosition> expected) {
  static_cast<void>(at_eof);
  if (buf.size() < kRecHeaderLen) {
    if (is_valid_short_record_prefix(buf, max_record, expected)) {
      return make_outcome(DecodeOutcome::kNeedMore);
    }
    return make_outcome(DecodeOutcome::kCorrupt);
  }
  if (!matches_magic(buf, kRecMagic) || get_u16_le(buf, kRecVersionOff) != kVersion) {
    return make_outcome(DecodeOutcome::kCorrupt);
  }
  const uint16_t kind = get_u16_le(buf, kRecKindOff);
  if (kind != kRecKindMutation) {
    return make_outcome(DecodeOutcome::kCorrupt);
  }
  if (get_u32_le(buf, kRecCrcOff) != crc32c(buf.subspan(0, kRecCrcOff))) {
    return make_outcome(DecodeOutcome::kCorrupt);
  }
  const uint32_t total_size = get_u32_le(buf, kRecTotalSizeOff);
  if (total_size < kRecOverhead || total_size > max_record) {
    return make_outcome(DecodeOutcome::kCorrupt);
  }
  const uint64_t epoch = get_u64_le(buf, kRecEpochOff);
  const uint64_t seq = get_u64_le(buf, kRecSeqOff);
  if (epoch == 0 || seq == 0 || seq == std::numeric_limits<uint64_t>::max() ||
      (expected && (epoch != expected->epoch || seq != expected->seq))) {
    return make_outcome(DecodeOutcome::kCorrupt);
  }
  if (total_size > buf.size()) {
    auto decoded = make_outcome(DecodeOutcome::kNeedMore);
    decoded.hdr.total_size = total_size;
    return decoded;
  }
  const size_t trailer_off = total_size - kTrailerCrcLen;
  if (get_u32_le(buf, trailer_off) != crc32c(buf.subspan(0, trailer_off))) {
    return make_outcome(DecodeOutcome::kCorrupt);
  }
  Decoded decoded;
  decoded.outcome = DecodeOutcome::kOk;
  decoded.hdr.kind = kind;
  decoded.hdr.total_size = total_size;
  decoded.hdr.epoch = epoch;
  decoded.hdr.seq = seq;
  std::copy_n(buf.begin() + static_cast<ptrdiff_t>(kRecOpIdOff), decoded.hdr.op_id.size(),
              decoded.hdr.op_id.begin());
  const size_t payload_len = total_size - kRecOverhead;
  if (payload_len > 0) {
    const auto* payload_ptr = std::bit_cast<const char*>(buf.data() + kRecHeaderLen);
    decoded.payload = std::string_view(payload_ptr, payload_len);
  }
  decoded.consumed = total_size;
  return decoded;
}

}
