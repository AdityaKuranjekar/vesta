// segment_writer: owns the active WAL segment
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "vesta/fs/fs.h"
#include "vesta/wal/format.h"

namespace vesta::wal {

class SegmentWriter {
 public:
  [[nodiscard]] static Result<SegmentWriter> create(fs::Fs& filesystem, std::string dir,
                                                    SegmentHeader header);
  [[nodiscard]] static Result<SegmentWriter> resume(fs::Fs& filesystem, std::string path,
                                                    SegmentHeader header, uint64_t end_offset,
                                                    uint64_t next_seq);

  SegmentWriter(SegmentWriter&&) noexcept;
  SegmentWriter& operator=(SegmentWriter&&) noexcept;
  ~SegmentWriter();
  SegmentWriter(const SegmentWriter&) = delete;
  SegmentWriter& operator=(const SegmentWriter&) = delete;

  [[nodiscard]] Status append(std::span<const std::byte> encoded_record);
  [[nodiscard]] Status sync();
  [[nodiscard]] Status seal();
  [[nodiscard]] uint64_t bytes() const;
  [[nodiscard]] uint64_t next_seq() const;
  [[nodiscard]] const std::string& path() const;
  [[nodiscard]] const SegmentHeader& header() const;
  [[nodiscard]] bool sealed() const;

 private:
  struct Impl;
  explicit SegmentWriter(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace vesta::wal
