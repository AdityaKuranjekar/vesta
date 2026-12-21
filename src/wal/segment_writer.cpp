// segment_writer: publishes and appends WAL segments
#include "vesta/wal/segment_writer.h"

#include <filesystem>
#include <limits>

namespace vesta::wal {

struct SegmentWriter::Impl {
  std::unique_ptr<fs::File> file;
  std::string path;
  SegmentHeader header;
  uint64_t end_offset;
  uint64_t next_seq;
  bool sealed = false;
  Status failure{};
};

SegmentWriter::SegmentWriter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SegmentWriter::SegmentWriter(SegmentWriter&&) noexcept = default;
SegmentWriter& SegmentWriter::operator=(SegmentWriter&&) noexcept = default;
SegmentWriter::~SegmentWriter() = default;

Result<SegmentWriter> SegmentWriter::create(fs::Fs& fs, std::string dir, SegmentHeader header) {
  if (header.first_seq == 0 || header.first_seq == std::numeric_limits<uint64_t>::max() ||
      header.epoch == 0) {
    return make_error(Code::kInvalidArgument, "invalid WAL segment header");
  }
  if (dir.empty()) {
    dir = ".";
  }
  const auto path =
      (std::filesystem::path(dir) / (std::to_string(header.first_seq) + ".wal")).string();
  const auto tmp = path + ".tmp";
  auto exists = fs.exists(path);
  if (!exists) {
    return std::unexpected(exists.error());
  }
  if (*exists) {
    return make_error(Code::kAlreadyExists, path);
  }
  auto stale = fs.exists(tmp);
  if (!stale) {
    return std::unexpected(stale.error());
  }
  if (*stale) {
    if (auto status = fs.unlink(tmp); !status.ok()) {
      return std::unexpected(status);
    }
  }
  auto file = fs.open(tmp, fs::OpenMode::kCreateExcl);
  if (!file) {
    return std::unexpected(file.error());
  }
  const auto data = encode_segment_header(header);
  if (auto status = fs::write_all(**file, 0, data); !status.ok()) {
    return std::unexpected(status);
  }
  if (auto status = (*file)->sync_all(); !status.ok()) {
    return std::unexpected(status);
  }
  if (auto status = fs.rename(tmp, path); !status.ok()) {
    return std::unexpected(status);
  }
  if (auto status = fs.sync_dir(dir); !status.ok()) {
    return std::unexpected(status);
  }
  return SegmentWriter(
      std::make_unique<Impl>(std::move(*file), path, header, kSegHeaderLen, header.first_seq));
}

Result<SegmentWriter> SegmentWriter::resume(fs::Fs& fs, std::string path, SegmentHeader header,
                                            uint64_t end_offset, uint64_t next_seq) {
  if (end_offset < kSegHeaderLen || next_seq < header.first_seq) {
    return make_error(Code::kInvalidArgument, "invalid WAL resume position");
  }
  auto file = fs.open(path, fs::OpenMode::kReadWrite);
  if (!file) {
    return std::unexpected(file.error());
  }
  auto size = (*file)->size();
  if (!size) {
    return std::unexpected(size.error());
  }
  if (*size != end_offset) {
    return make_error(Code::kInvalidArgument, "WAL resume position differs from file size");
  }
  return SegmentWriter(
      std::make_unique<Impl>(std::move(*file), std::move(path), header, end_offset, next_seq));
}

Status SegmentWriter::append(std::span<const std::byte> encoded_record) {
  if (!impl_->failure.ok()) {
    return impl_->failure;
  }
  if (impl_->sealed) {
    return make_status(Code::kInvalidArgument, "WAL segment is sealed");
  }
  constexpr auto max_size = std::numeric_limits<uint32_t>::max();
  if (encoded_record.size() > max_size ||
      encoded_record.size() > std::numeric_limits<uint64_t>::max() - impl_->end_offset) {
    return make_status(Code::kLimitExceeded, "WAL record size exceeds limit");
  }
  const auto decoded = decode_record(encoded_record, true, max_size);
  if (decoded.outcome != DecodeOutcome::kOk || decoded.consumed != encoded_record.size() ||
      decoded.hdr.seq != impl_->next_seq || decoded.hdr.epoch != impl_->header.epoch) {
    return make_status(Code::kInvalidArgument, "invalid record for WAL append");
  }
  impl_->failure = fs::write_all(*impl_->file, impl_->end_offset, encoded_record);
  if (impl_->failure.ok()) {
    impl_->end_offset += encoded_record.size();
    ++impl_->next_seq;
  }
  return impl_->failure;
}

Status SegmentWriter::sync() {
  if (impl_->failure.ok()) {
    impl_->failure = impl_->file->sync_data();
  }
  return impl_->failure;
}

Status SegmentWriter::seal() {
  if (impl_->sealed) {
    return impl_->failure;
  }
  auto status = sync();
  if (status.ok()) {
    impl_->sealed = true;
  }
  return status;
}

uint64_t SegmentWriter::bytes() const { return impl_->end_offset; }
uint64_t SegmentWriter::next_seq() const { return impl_->next_seq; }
const std::string& SegmentWriter::path() const { return impl_->path; }
const SegmentHeader& SegmentWriter::header() const { return impl_->header; }
bool SegmentWriter::sealed() const { return impl_->sealed; }

}
