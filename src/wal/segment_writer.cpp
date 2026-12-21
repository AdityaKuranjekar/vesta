// segment_writer: stub until T056
#include "vesta/wal/segment_writer.h"

namespace vesta::wal {

struct SegmentWriter::Impl {};

SegmentWriter::SegmentWriter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SegmentWriter::SegmentWriter(SegmentWriter&&) noexcept = default;
SegmentWriter& SegmentWriter::operator=(SegmentWriter&&) noexcept = default;
SegmentWriter::~SegmentWriter() = default;
Result<SegmentWriter> SegmentWriter::create(fs::Fs&, std::string, SegmentHeader) {
  unimplemented("SegmentWriter::create");
}
Result<SegmentWriter> SegmentWriter::resume(fs::Fs&, std::string, SegmentHeader, uint64_t,
                                            uint64_t) {
  unimplemented("SegmentWriter::resume");
}
Status SegmentWriter::append(std::span<const std::byte>) { unimplemented("SegmentWriter::append"); }
Status SegmentWriter::sync() { unimplemented("SegmentWriter::sync"); }
Status SegmentWriter::seal() { unimplemented("SegmentWriter::seal"); }
uint64_t SegmentWriter::bytes() const { unimplemented("SegmentWriter::bytes"); }
uint64_t SegmentWriter::next_seq() const { unimplemented("SegmentWriter::next_seq"); }
const std::string& SegmentWriter::path() const { unimplemented("SegmentWriter::path"); }
const SegmentHeader& SegmentWriter::header() const { unimplemented("SegmentWriter::header"); }
bool SegmentWriter::sealed() const { unimplemented("SegmentWriter::sealed"); }

}  // namespace vesta::wal
