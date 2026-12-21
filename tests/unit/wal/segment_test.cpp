// segment_test: verifies WAL publication and recovery with CrashFs
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "vesta/fs/crash_fs.h"
#include "vesta/wal/segment_reader.h"
#include "vesta/wal/segment_writer.h"

namespace vesta::wal {
namespace {

void check_replay(fs::CrashFs& fs, SegmentWriter& first) {
  for (uint64_t seq = 1; seq < 10; ++seq) {
    ASSERT_TRUE(first.append(encode_record(RecordHeader{.seq = seq}, "{}")).ok());
  }
  ASSERT_TRUE(first.seal().ok());
  EXPECT_TRUE(first.sealed());
  EXPECT_FALSE(first.append(encode_record(RecordHeader{.seq = 10}, "{}")).ok());

  const SegmentHeader active_header{.first_seq = 10};
  ASSERT_TRUE(SegmentWriter::create(fs, "d", active_header).has_value());
  auto replay = read_segments(fs, "d", 1, 1, {});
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
  auto streamed = for_each_record(
      fs, "d", 1, 1, {}, [&last_seq](const RecordHeader& header, std::string_view payload) {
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

  replay = read_segments(fs, "d", 1, 1, {});
  ASSERT_TRUE(replay.has_value());
  EXPECT_TRUE(replay->torn_tail);
  EXPECT_TRUE(replay->truncate_file);
  EXPECT_EQ(replay->truncate_at, active->bytes());
  ASSERT_TRUE(SegmentWriter::create(fs, "d", SegmentHeader{.first_seq = 11}).has_value());
  replay = read_segments(fs, "d", 1, 1, {});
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

}
}
