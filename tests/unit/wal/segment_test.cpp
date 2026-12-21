// segment_test: verifies WAL publication and recovery with CrashFs
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>
#include <string>

#include "vesta/fs/crash_fs.h"
#include "vesta/wal/segment_reader.h"
#include "vesta/wal/segment_writer.h"

namespace vesta::wal {
namespace {

constexpr uint32_t kMaxRecord = 64;

void check_replay(fs::CrashFs& fs, SegmentWriter& first) {
  for (uint64_t seq = 1; seq < 10; ++seq) {
    ASSERT_TRUE(first.append(encode_record(RecordHeader{.seq = seq}, "{}")).ok());
  }
  ASSERT_TRUE(first.seal().ok());
  EXPECT_TRUE(first.sealed());
  EXPECT_FALSE(first.append(encode_record(RecordHeader{.seq = 10}, "{}")).ok());

  const SegmentHeader active_header{.first_seq = 10};
  ASSERT_TRUE(SegmentWriter::create(fs, "d", active_header).has_value());
  auto replay = read_segments(fs, "d", 1, 1, {}, kMaxRecord);
  ASSERT_TRUE(replay.has_value());
  ASSERT_EQ(replay->items.size(), 9U);
  EXPECT_EQ(replay->active_path, "d/10.wal");
  EXPECT_EQ(replay->active_first_seq, 10U);
  EXPECT_EQ(replay->truncate_at, kSegHeaderLen);
  EXPECT_FALSE(replay->truncate_file);

  auto active = SegmentWriter::resume(fs, replay->active_path, active_header, replay->truncate_at,
                                      replay->active_first_seq);
  ASSERT_TRUE(active.has_value());
  ASSERT_TRUE(active->append(encode_record(RecordHeader{.seq = 10}, "{}")).ok());
  uint64_t last_seq = 0;
  auto streamed =
      for_each_record(fs, "d", 1, 1, {}, kMaxRecord,
                      [&last_seq](const RecordHeader& header, std::string_view payload) {
                        EXPECT_EQ(header.seq, last_seq + 1);
                        EXPECT_EQ(payload, "{}");
                        last_seq = header.seq;
                        return Status{};
                      });
  ASSERT_TRUE(streamed.has_value());
  EXPECT_TRUE(streamed->items.empty());
  EXPECT_EQ(last_seq, 10U);

  auto file = fs.open(active->path(), fs::OpenMode::kReadWrite);
  ASSERT_TRUE(file.has_value());
  const auto record = encode_record(RecordHeader{.seq = 11}, "{}");
  const auto prefix = std::span(record).first(record.size() - 1);
  ASSERT_TRUE(fs::write_all(**file, active->bytes(), prefix).ok());

  replay = read_segments(fs, "d", 1, 1, {}, kMaxRecord);
  ASSERT_TRUE(replay.has_value());
  EXPECT_TRUE(replay->torn_tail);
  EXPECT_TRUE(replay->truncate_file);
  EXPECT_EQ(replay->truncate_at, active->bytes());
  ASSERT_TRUE(SegmentWriter::create(fs, "d", SegmentHeader{.first_seq = 11}).has_value());
  replay = read_segments(fs, "d", 1, 1, {}, kMaxRecord);
  ASSERT_FALSE(replay.has_value());
  EXPECT_EQ(replay.error().code, Code::kCorruption);
  EXPECT_THAT(replay.error().msg, testing::HasSubstr("10.wal"));
}

TEST(INV_3, SegmentCreateOrder) {
  fs::CrashFs fs(1);
  ASSERT_TRUE(fs.mkdir("d").ok());
  ASSERT_TRUE(fs.sync_dir(".").ok());
  fs.clear_trace();

  auto writer = SegmentWriter::create(fs, "d", SegmentHeader{});
  ASSERT_TRUE(writer.has_value());
  EXPECT_THAT(fs.trace(), testing::ElementsAre("open d/1.wal.tmp create_excl",
                                               "write d/1.wal.tmp 0 48", "sync_all d/1.wal.tmp",
                                               "rename d/1.wal.tmp d/1.wal", "sync_dir d"));
  const auto durable = fs.durable_bytes("d/1.wal");
  ASSERT_TRUE(durable.has_value());
  EXPECT_THAT(*durable, testing::ElementsAreArray(encode_segment_header(SegmentHeader{})));
  ASSERT_NO_FATAL_FAILURE(check_replay(fs, *writer));
}

TEST(INV_4, SegmentWriterFencesAfterFailedSync) {
  fs::CrashFs fs(1);
  auto writer = SegmentWriter::create(fs, ".", SegmentHeader{});
  ASSERT_TRUE(writer.has_value());
  ASSERT_TRUE(writer->append(encode_record(RecordHeader{.seq = 1}, "{}")).ok());

  fs.inject(fs::FaultKind::kSyncEio, fs.op_count());
  ASSERT_EQ(writer->sync().code, Code::kIoError);
  fs.clear_trace();
  EXPECT_EQ(writer->append(encode_record(RecordHeader{.seq = 2}, "{}")).code, Code::kIoError);
  EXPECT_EQ(writer->sync().code, Code::kIoError);
  EXPECT_EQ(writer->seal().code, Code::kIoError);
  EXPECT_EQ(writer->next_seq(), 2U);
  EXPECT_FALSE(writer->sealed());
  EXPECT_TRUE(fs.trace().empty());
}

TEST(INV_4, SegmentWriterFencesAfterPartialWriteFailure) {
  fs::CrashFs fs(1);
  auto writer = SegmentWriter::create(fs, ".", SegmentHeader{});
  ASSERT_TRUE(writer.has_value());
  const auto record = encode_record(RecordHeader{.seq = 1}, "{}");

  fs.inject(fs::FaultKind::kShortWrite, fs.op_count());
  fs.inject(fs::FaultKind::kWriteEio, fs.op_count() + 1);
  ASSERT_EQ(writer->append(record).code, Code::kIoError);
  EXPECT_EQ(writer->bytes(), kSegHeaderLen);
  EXPECT_EQ(writer->next_seq(), 1U);
  fs.clear_trace();
  EXPECT_EQ(writer->append(record).code, Code::kIoError);
  EXPECT_EQ(writer->sync().code, Code::kIoError);
  EXPECT_TRUE(fs.trace().empty());
}

TEST(INV_9, ShortHeaderMustMatchExpectedRecord) {
  fs::CrashFs fs(1);
  auto writer = SegmentWriter::create(fs, ".", SegmentHeader{});
  ASSERT_TRUE(writer.has_value());
  ASSERT_TRUE(writer->append(encode_record(RecordHeader{.seq = 1}, "{}")).ok());
  auto file = fs.open(writer->path(), fs::OpenMode::kReadWrite);
  ASSERT_TRUE(file.has_value());
  const auto offset = writer->bytes();
  const auto record = encode_record(RecordHeader{.seq = 2}, "{}");

  for (size_t cut = 1; cut < kRecHeaderLen; ++cut) {
    SCOPED_TRACE(cut);
    ASSERT_TRUE(fs::write_all(**file, offset, std::span(record).first(cut)).ok());
    const auto replay = read_segments(fs, ".", 1, 1, {}, kMaxRecord);
    ASSERT_TRUE(replay.has_value());
    EXPECT_TRUE(replay->torn_tail);
    EXPECT_EQ(replay->truncate_at, offset);
  }

  for (size_t byte : {12U, 20U, 44U, 45U, 46U}) {
    SCOPED_TRACE(byte);
    auto bad_record = record;
    bad_record[byte] ^= std::byte{1};
    ASSERT_TRUE(fs::write_all(**file, offset, std::span(bad_record).first(byte + 1)).ok());
    ASSERT_TRUE((*file)->truncate(offset + byte + 1).ok());
    const auto replay = read_segments(fs, ".", 1, 1, {}, kMaxRecord);
    if (replay) {
      ADD_FAILURE() << "Contradictory header was accepted";
    } else {
      EXPECT_EQ(replay.error().code, Code::kCorruption);
    }
  }
}

TEST(INV_9, ReplayRejectsOversizedRecordBeforeReadingBody) {
  fs::CrashFs fs(1);
  auto writer = SegmentWriter::create(fs, ".", SegmentHeader{});
  ASSERT_TRUE(writer.has_value());
  const auto record =
      encode_record(RecordHeader{.seq = 1}, std::string(kMaxRecord + 1 - kRecOverhead, 'x'));
  ASSERT_TRUE(writer->append(record).ok());
  bool visited = false;
  const auto visitor = [&visited](const RecordHeader&, std::string_view) {
    visited = true;
    return Status{};
  };
  const auto replay = for_each_record(fs, ".", 1, 1, {}, kMaxRecord, visitor);
  ASSERT_FALSE(replay.has_value());
  EXPECT_EQ(replay.error().code, Code::kCorruption);
  EXPECT_FALSE(visited);

  const auto within_limit = read_segments(fs, ".", 1, 1, {}, kMaxRecord + 1);
  ASSERT_TRUE(within_limit.has_value());
  ASSERT_EQ(within_limit->items.size(), 1U);
  EXPECT_EQ(within_limit->items.front().hdr.total_size, kMaxRecord + 1);

  auto file = fs.open(writer->path(), fs::OpenMode::kReadWrite);
  ASSERT_TRUE(file.has_value());
  ASSERT_TRUE((*file)->truncate(kSegHeaderLen + kRecHeaderLen).ok());
  const auto header_only = read_segments(fs, ".", 1, 1, {}, kMaxRecord);
  ASSERT_FALSE(header_only.has_value());
  EXPECT_EQ(header_only.error().code, Code::kCorruption);
  const auto within_limit_header = read_segments(fs, ".", 1, 1, {}, kMaxRecord + 1);
  ASSERT_TRUE(within_limit_header.has_value());
  EXPECT_TRUE(within_limit_header->torn_tail);

  ASSERT_TRUE((*file)->truncate(kSegHeaderLen + 9).ok());
  const auto size_prefix = read_segments(fs, ".", 1, 1, {}, kMaxRecord);
  ASSERT_FALSE(size_prefix.has_value());
  EXPECT_EQ(size_prefix.error().code, Code::kCorruption);
}

TEST(INV_9, MissingRequiredSegmentIsCorruption) {
  fs::CrashFs fs(1);
  ASSERT_TRUE(fs.mkdir("d").ok());
  ASSERT_TRUE(SegmentWriter::create(fs, "d", SegmentHeader{}).has_value());
  ASSERT_TRUE(fs.unlink("d/1.wal").ok());

  const auto replay = read_segments(fs, "d", 1, 1, {}, kMaxRecord);
  ASSERT_FALSE(replay.has_value());
  EXPECT_EQ(replay.error().code, Code::kCorruption);
  EXPECT_THAT(replay.error().msg, testing::HasSubstr("d/1.wal"));

  ASSERT_TRUE(SegmentWriter::create(fs, "d", SegmentHeader{}).has_value());
  const auto after_snapshot = read_segments(fs, "d", 2, 1, {}, kMaxRecord);
  ASSERT_FALSE(after_snapshot.has_value());
  EXPECT_EQ(after_snapshot.error().code, Code::kCorruption);
  EXPECT_THAT(after_snapshot.error().msg, testing::HasSubstr("d/2.wal"));
}

TEST(INV_9, SizeFlipMidFileStopsStartup) {
  fs::CrashFs fs(1);
  auto writer = SegmentWriter::create(fs, ".", SegmentHeader{});
  ASSERT_TRUE(writer.has_value());
  const auto first = encode_record(RecordHeader{.seq = 1}, "{}");
  ASSERT_TRUE(writer->append(first).ok());
  ASSERT_TRUE(writer->append(encode_record(RecordHeader{.seq = 2}, "{}")).ok());
  auto file = fs.open(writer->path(), fs::OpenMode::kReadWrite);
  ASSERT_TRUE(file.has_value());

  for (size_t offset = 8; offset < 12; ++offset) {
    for (uint8_t mask : {uint8_t{0x01}, uint8_t{0x10}, uint8_t{0x80}, uint8_t{0xFF}}) {
      SCOPED_TRACE(offset);
      SCOPED_TRACE(mask);
      auto bad_record = first;
      bad_record[offset] ^= static_cast<std::byte>(mask);
      ASSERT_TRUE(fs::write_all(**file, kSegHeaderLen, bad_record).ok());
      const auto replay =
          read_segments(fs, ".", 1, 1, {}, std::numeric_limits<uint32_t>::max());
      ASSERT_FALSE(replay.has_value());
      EXPECT_EQ(replay.error().code, Code::kCorruption);
      EXPECT_THAT(replay.error().msg, testing::HasSubstr("1.wal"));
    }
  }
}

}
}
