// wal_format_test: INV-8 codec integrity and CRC32C tests
// SPEC: spec.md#wal-format-v1
#include "vesta/wal/format.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vesta::wal {
namespace {

constexpr uint32_t kMaxRecord = 1u << 20;

std::vector<std::byte> from_hex(std::string_view hex) {
  EXPECT_EQ(hex.size() % 2, 0u);
  auto nibble = [](char c) -> uint8_t {
    if (c >= '0' && c <= '9') {
      return static_cast<uint8_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
      return static_cast<uint8_t>(c - 'a' + 10);
    }
    return static_cast<uint8_t>(c - 'A' + 10);
  };
  std::vector<std::byte> out;
  out.reserve(hex.size() / 2);
  for (size_t i = 0; i < hex.size(); i += 2) {
    const uint8_t value = static_cast<uint8_t>((nibble(hex[i]) << 4u) | nibble(hex[i + 1]));
    out.push_back(static_cast<std::byte>(value));
  }
  return out;
}

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> out(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    out[i] = static_cast<std::byte>(static_cast<unsigned char>(text[i]));
  }
  return out;
}

void write_u16_le(std::span<std::byte> buf, size_t off, uint16_t value) {
  buf[off] = static_cast<std::byte>(value & 0xFFu);
  buf[off + 1] = static_cast<std::byte>((value >> 8u) & 0xFFu);
}

void write_u32_le(std::span<std::byte> buf, size_t off, uint32_t value) {
  for (size_t i = 0; i < 4; ++i) {
    buf[off + i] = static_cast<std::byte>((value >> (8u * i)) & 0xFFu);
  }
}

void write_u64_le(std::span<std::byte> buf, size_t off, uint64_t value) {
  for (size_t i = 0; i < 8; ++i) {
    buf[off + i] = static_cast<std::byte>((value >> (8u * i)) & 0xFFu);
  }
}

RecordHeader make_sample_header(uint64_t seq = 1, uint64_t epoch = 1) {
  RecordHeader hdr;
  hdr.kind = kRecKindMutation;
  hdr.total_size = 999999;
  hdr.epoch = epoch;
  hdr.seq = seq;
  hdr.op_id.fill(std::byte{0x11});
  return hdr;
}

std::vector<std::byte> craft_record_with_recomputed_crcs(uint16_t version, uint16_t kind,
                                                         uint32_t declared_total_size,
                                                         uint64_t epoch, uint64_t seq,
                                                         std::string_view payload) {
  std::vector<std::byte> buf(kRecOverhead + payload.size());
  const std::span<std::byte> view(buf);
  for (size_t i = 0; i < kRecMagic.size(); ++i) {
    view[i] = static_cast<std::byte>(static_cast<unsigned char>(kRecMagic[i]));
  }
  write_u16_le(view, 4, version);
  write_u16_le(view, 6, kind);
  write_u32_le(view, 8, declared_total_size);
  write_u64_le(view, 12, epoch);
  write_u64_le(view, 20, seq);
  for (size_t i = 0; i < 16; ++i) {
    view[28 + i] = std::byte{0x22};
  }
  write_u32_le(view, 44, crc32c(std::span<const std::byte>(buf.data(), 44)));
  for (size_t i = 0; i < payload.size(); ++i) {
    view[48 + i] = static_cast<std::byte>(static_cast<unsigned char>(payload[i]));
  }
  const size_t trailer_off = buf.size() - 4;
  write_u32_le(view, trailer_off, crc32c(std::span<const std::byte>(buf.data(), trailer_off)));
  return buf;
}

TEST(INV_8, Crc32cVector) {
  EXPECT_EQ(crc32c({}), 0x00000000u);
  EXPECT_EQ(crc32c(to_bytes("123456789")), 0xE3069283u);

  std::array<std::byte, 32> zeros{};
  EXPECT_EQ(crc32c(zeros), 0x8A9136AAu);

  std::array<std::byte, 32> ones{};
  ones.fill(std::byte{0xFF});
  EXPECT_EQ(crc32c(ones), 0x62A8AB43u);

  std::array<std::byte, 32> seq{};
  for (size_t i = 0; i < seq.size(); ++i) {
    seq[i] = static_cast<std::byte>(i);
  }
  EXPECT_EQ(crc32c(seq), 0x46DD794Eu);
}

TEST(INV_8, GoldenSegmentHeader) {
  SegmentHeader hdr;
  for (size_t i = 0; i < hdr.store_uuid.size(); ++i) {
    hdr.store_uuid[i] = static_cast<std::byte>(i);
  }
  hdr.first_seq = 1;
  hdr.epoch = 1;

  const auto encoded = encode_segment_header(hdr);
  const auto expected = from_hex(
      "564553544157414c"
      "0100"
      "3000"
      "000102030405060708090a0b0c0d0e0f"
      "0100000000000000"
      "0100000000000000"
      "207f97d2");
  ASSERT_EQ(encoded.size(), expected.size());
  EXPECT_TRUE(std::equal(encoded.begin(), encoded.end(), expected.begin()));

  const auto decoded = decode_segment_header(encoded);
  ASSERT_TRUE(decoded.has_value());
  EXPECT_EQ(decoded->store_uuid, hdr.store_uuid);
  EXPECT_EQ(decoded->first_seq, 1u);
  EXPECT_EQ(decoded->epoch, 1u);

  SegmentHeader le_hdr = hdr;
  le_hdr.first_seq = 0x0102030405060708ull;
  le_hdr.epoch = 0x1122334455667788ull;
  const auto le_encoded = encode_segment_header(le_hdr);
  const auto le_expected = from_hex(
      "564553544157414c"
      "0100"
      "3000"
      "000102030405060708090a0b0c0d0e0f"
      "0807060504030201"
      "8877665544332211"
      "a17fd5e0");
  ASSERT_EQ(le_encoded.size(), le_expected.size());
  EXPECT_TRUE(std::equal(le_encoded.begin(), le_encoded.end(), le_expected.begin()));

  std::vector<std::byte> with_trailing(le_encoded.begin(), le_encoded.end());
  with_trailing.push_back(std::byte{0xAA});
  const auto le_decoded = decode_segment_header(with_trailing);
  ASSERT_TRUE(le_decoded.has_value());
  EXPECT_EQ(le_decoded->first_seq, le_hdr.first_seq);
  EXPECT_EQ(le_decoded->epoch, le_hdr.epoch);

  for (size_t cut = 0; cut < encoded.size(); ++cut) {
    const auto res = decode_segment_header(std::span<const std::byte>(encoded).subspan(0, cut));
    ASSERT_FALSE(res.has_value()) << "cut=" << cut;
    EXPECT_EQ(res.error().code, Code::kCorruption);
  }
}

TEST(INV_8, GoldenRecord) {
  constexpr std::string_view kPayload = R"({"k":"create","s":"s1","t":"t1","v":"1"})";
  const RecordHeader hdr = make_sample_header(1, 1);

  const auto encoded = encode_record(hdr, kPayload);
  const auto expected = from_hex(
      "56524543"
      "0100"
      "0100"
      "5c000000"
      "0100000000000000"
      "0100000000000000"
      "11111111111111111111111111111111"
      "f7fafda8"
      "7b226b223a22637265617465222c2273223a227331222c2274223a227431222c2276223a2231227d"
      "7d1dd226");
  ASSERT_EQ(encoded.size(), expected.size());
  EXPECT_EQ(encoded, expected);

  const Decoded decoded = decode_record(encoded, true, kMaxRecord);
  ASSERT_EQ(decoded.outcome, DecodeOutcome::kOk);
  EXPECT_EQ(decoded.consumed, encoded.size());
  EXPECT_EQ(decoded.hdr.kind, kRecKindMutation);
  EXPECT_EQ(decoded.hdr.total_size, encoded.size());
  EXPECT_EQ(decoded.hdr.epoch, 1u);
  EXPECT_EQ(decoded.hdr.seq, 1u);
  EXPECT_EQ(decoded.hdr.op_id, hdr.op_id);
  EXPECT_EQ(decoded.payload, kPayload);

  const auto empty_rec = encode_record(make_sample_header(2, 1), "");
  ASSERT_EQ(empty_rec.size(), kRecOverhead);
  const Decoded empty_decoded = decode_record(empty_rec, true, kMaxRecord);
  ASSERT_EQ(empty_decoded.outcome, DecodeOutcome::kOk);
  EXPECT_EQ(empty_decoded.consumed, kRecOverhead);
  EXPECT_TRUE(empty_decoded.payload.empty());

  std::vector<std::byte> two_records = encoded;
  two_records.insert(two_records.end(), empty_rec.begin(), empty_rec.end());
  const Decoded first = decode_record(two_records, true, kMaxRecord);
  ASSERT_EQ(first.outcome, DecodeOutcome::kOk);
  EXPECT_EQ(first.consumed, encoded.size());
  EXPECT_EQ(first.hdr.seq, 1u);
  const Decoded second = decode_record(
      std::span<const std::byte>(two_records).subspan(first.consumed), true, kMaxRecord);
  ASSERT_EQ(second.outcome, DecodeOutcome::kOk);
  EXPECT_EQ(second.consumed, empty_rec.size());
  EXPECT_EQ(second.hdr.seq, 2u);
}

TEST(INV_8, BitFlipEveryByte) {
  SegmentHeader seg_hdr;
  seg_hdr.first_seq = 7;
  seg_hdr.epoch = 3;
  const auto seg_bytes = encode_segment_header(seg_hdr);
  for (size_t i = 0; i < seg_bytes.size(); ++i) {
    for (uint8_t bit = 0; bit < 8; ++bit) {
      auto mutated = seg_bytes;
      mutated[i] ^= static_cast<std::byte>(1u << bit);
      const auto res = decode_segment_header(mutated);
      ASSERT_FALSE(res.has_value()) << "byte " << i << " bit " << static_cast<int>(bit);
      EXPECT_EQ(res.error().code, Code::kCorruption);
    }
  }

  const auto rec_bytes = encode_record(make_sample_header(42, 2), R"({"k":"commit","v":"2"})");
  for (size_t i = 0; i < rec_bytes.size(); ++i) {
    for (uint8_t bit = 0; bit < 8; ++bit) {
      auto mutated = rec_bytes;
      mutated[i] ^= static_cast<std::byte>(1u << bit);
      const Decoded res = decode_record(mutated, true, kMaxRecord);
      EXPECT_EQ(res.outcome, DecodeOutcome::kCorrupt)
          << "byte " << i << " bit " << static_cast<int>(bit);
    }
  }
}

TEST(INV_8, Overflow) {
  for (uint32_t bad_size : {0u, 1u, 47u, 48u, 51u}) {
    const auto rec =
        craft_record_with_recomputed_crcs(kVersion, kRecKindMutation, bad_size, 1, 1, "{}");
    EXPECT_EQ(decode_record(rec, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);
  }

  for (uint32_t over_size : {kMaxRecord + 1, std::numeric_limits<uint32_t>::max()}) {
    const auto rec =
        craft_record_with_recomputed_crcs(kVersion, kRecKindMutation, over_size, 1, 1, "{}");
    EXPECT_EQ(decode_record(rec, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);
    EXPECT_EQ(decode_record(rec, false, kMaxRecord).outcome, DecodeOutcome::kCorrupt);
  }

  const auto valid_rec = encode_record(make_sample_header(1, 1), "{}");
  EXPECT_EQ(decode_record(valid_rec, true, static_cast<uint32_t>(valid_rec.size() - 1)).outcome,
            DecodeOutcome::kCorrupt);
  EXPECT_EQ(decode_record(valid_rec, true, 51).outcome, DecodeOutcome::kCorrupt);

  const auto zero_seq =
      craft_record_with_recomputed_crcs(kVersion, kRecKindMutation, 54, 1, 0, "{}");
  EXPECT_EQ(decode_record(zero_seq, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);

  const auto max_seq = craft_record_with_recomputed_crcs(
      kVersion, kRecKindMutation, 54, 1, std::numeric_limits<uint64_t>::max(), "{}");
  EXPECT_EQ(decode_record(max_seq, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);

  const auto zero_epoch =
      craft_record_with_recomputed_crcs(kVersion, kRecKindMutation, 54, 0, 1, "{}");
  EXPECT_EQ(decode_record(zero_epoch, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);

  const auto bad_ver = craft_record_with_recomputed_crcs(2, kRecKindMutation, 54, 1, 1, "{}");
  EXPECT_EQ(decode_record(bad_ver, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);

  const auto bad_kind = craft_record_with_recomputed_crcs(kVersion, 2, 54, 1, 1, "{}");
  EXPECT_EQ(decode_record(bad_kind, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);

  SegmentHeader seg_zero_seq;
  seg_zero_seq.first_seq = 0;
  seg_zero_seq.epoch = 1;
  EXPECT_FALSE(decode_segment_header(encode_segment_header(seg_zero_seq)).has_value());

  SegmentHeader seg_max_seq;
  seg_max_seq.first_seq = std::numeric_limits<uint64_t>::max();
  seg_max_seq.epoch = 1;
  EXPECT_FALSE(decode_segment_header(encode_segment_header(seg_max_seq)).has_value());

  SegmentHeader seg_zero_epoch;
  seg_zero_epoch.first_seq = 1;
  seg_zero_epoch.epoch = 0;
  EXPECT_FALSE(decode_segment_header(encode_segment_header(seg_zero_epoch)).has_value());
}

TEST(INV_8, SizeFieldFlipIsCorrupt) {
  const auto rec = encode_record(make_sample_header(1, 1), R"({"k":"create","s":"abc"})");

  for (size_t off = 8; off < 12; ++off) {
    for (uint8_t mask : {uint8_t{0x01}, uint8_t{0x10}, uint8_t{0x80}, uint8_t{0xFF}}) {
      auto mutated = rec;
      mutated[off] ^= static_cast<std::byte>(mask);
      EXPECT_EQ(decode_record(mutated, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);
      EXPECT_EQ(decode_record(mutated, false, kMaxRecord).outcome, DecodeOutcome::kCorrupt);
    }
  }

  for (size_t cut = 0; cut < rec.size(); ++cut) {
    const auto prefix = std::span<const std::byte>(rec).subspan(0, cut);
    EXPECT_EQ(decode_record(prefix, true, kMaxRecord).outcome, DecodeOutcome::kNeedMore)
        << "cut=" << cut;
    EXPECT_EQ(decode_record(prefix, false, kMaxRecord).outcome, DecodeOutcome::kNeedMore)
        << "cut=" << cut;
  }

  std::array<std::byte, 16> zero_tail{};
  EXPECT_EQ(decode_record(zero_tail, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);

  for (size_t i = 0; i < 8; ++i) {
    std::vector<std::byte> short_bad(rec.begin(), rec.begin() + static_cast<ptrdiff_t>(i + 1));
    short_bad[i] ^= std::byte{0x01};
    EXPECT_EQ(decode_record(short_bad, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt)
        << "short corrupt byte " << i;
  }

  std::vector<std::byte> short_over_size(rec.begin(), rec.begin() + 12);
  write_u32_le(short_over_size, 8, kMaxRecord + 1);
  EXPECT_EQ(decode_record(short_over_size, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);

  std::vector<std::byte> short_under_size(rec.begin(), rec.begin() + 12);
  write_u32_le(short_under_size, 8, 10);
  EXPECT_EQ(decode_record(short_under_size, true, kMaxRecord).outcome, DecodeOutcome::kCorrupt);
}

TEST(INV_9, SizeFlipMidFileStopsStartup) {
  const auto seg_hdr = encode_segment_header(SegmentHeader{});
  const auto rec1 = encode_record(make_sample_header(1, 1), R"({"k":"create","v":"1"})");
  const auto rec2 = encode_record(make_sample_header(2, 1), R"({"k":"commit","v":"2"})");

  std::vector<std::byte> segment(seg_hdr.begin(), seg_hdr.end());
  segment.insert(segment.end(), rec1.begin(), rec1.end());
  segment.insert(segment.end(), rec2.begin(), rec2.end());

  for (size_t off = 8; off < 12; ++off) {
    for (uint8_t mask : {uint8_t{0x01}, uint8_t{0x10}, uint8_t{0x80}, uint8_t{0xFF}}) {
      auto mutated = segment;
      mutated[kSegHeaderLen + off] ^= static_cast<std::byte>(mask);

      const auto hdr = decode_segment_header(mutated);
      ASSERT_TRUE(hdr.has_value());
      const auto records = std::span<const std::byte>(mutated).subspan(kSegHeaderLen);

      const Decoded at_eof = decode_record(records, true, kMaxRecord);
      EXPECT_EQ(at_eof.outcome, DecodeOutcome::kCorrupt);
      EXPECT_EQ(at_eof.consumed, 0u);

      const Decoded mid_stream = decode_record(records, false, kMaxRecord);
      EXPECT_EQ(mid_stream.outcome, DecodeOutcome::kCorrupt);
      EXPECT_EQ(mid_stream.consumed, 0u);
    }
  }
}

}  // namespace
}  // namespace vesta::wal
