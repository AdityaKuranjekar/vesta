// segment_reader: streams WAL replay and detects torn tails
// SPEC: spec.md#wal-format-v1
#include "vesta/wal/segment_reader.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <ranges>

namespace vesta::wal {
namespace {

Status read_exact(fs::File& file, uint64_t offset, std::span<std::byte> out) {
  while (!out.empty()) {
    auto count = file.read_at(offset, out);
    if (!count) {
      return count.error();
    }
    if (*count == 0 || *count > out.size()) {
      return make_status(Code::kIoError, "short WAL read");
    }
    offset += *count;
    out = out.subspan(*count);
  }
  return {};
}

Result<Decoded> read_record(fs::File& file, uint64_t offset, uint64_t remaining,
                            RecordPosition expected, uint32_t max_record,
                            std::vector<std::byte>& bytes) {
  bytes.resize(std::min<uint64_t>(remaining, kRecHeaderLen));
  if (auto status = read_exact(file, offset, bytes); !status.ok()) {
    return std::unexpected(status);
  }
  const auto decoded = decode_record(bytes, remaining == bytes.size(), max_record, expected);
  const auto length = decoded.hdr.total_size;
  if (decoded.outcome != DecodeOutcome::kNeedMore || length == 0 || length > remaining) {
    return decoded;
  }

  bytes.resize(length);
  if (auto status =
          read_exact(file, offset + kRecHeaderLen, std::span(bytes).subspan(kRecHeaderLen));
      !status.ok()) {
    return std::unexpected(status);
  }
  return decode_record(bytes, length == remaining, max_record, expected);
}

}

Result<ReplayResult> for_each_record(fs::Fs& fs, const std::string& dir, uint64_t from_seq,
                                     uint64_t expect_epoch, const std::array<std::byte, 16>& uuid,
                                     uint32_t max_record, const RecordVisitor& visitor) {
  const std::string directory = dir.empty() ? "." : dir;
  auto names = fs.list(directory);
  if (!names) {
    return std::unexpected(names.error());
  }
  std::vector<std::pair<uint64_t, std::string>> segments;
  for (const auto& name : *names) {
    constexpr std::string_view suffix = ".wal";
    if (!name.ends_with(suffix)) {
      continue;
    }
    const std::string_view digits(name.data(), name.size() - suffix.size());
    uint64_t first_seq = 0;
    const auto end = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), end, first_seq);
    if (parsed.ec != std::errc{} || parsed.ptr != end || first_seq == 0 || digits.front() == '0') {
      return make_error(Code::kCorruption, "segment=" + name + ": invalid WAL segment name");
    }
    if (first_seq >= from_seq) {
      segments.emplace_back(first_seq, name);
    }
  }
  if (segments.empty()) {
    const auto path = std::filesystem::path(directory) / (std::to_string(from_seq) + ".wal");
    return make_error(Code::kCorruption,
                      "segment=" + path.string() + ": missing required WAL segment");
  }
  std::ranges::sort(segments);

  ReplayResult result;
  uint64_t next_seq = from_seq;
  std::vector<std::byte> record_bytes;
  for (const auto& [first_seq, name] : segments) {
    const bool final = name == segments.back().second;
    const auto path = (std::filesystem::path(directory) / name).string();
    if (first_seq != next_seq) {
      return make_error(Code::kCorruption, "segment=" + path + ": discontinuous WAL segment");
    }
    auto file = fs.open(path, fs::OpenMode::kRead);
    if (!file) {
      return std::unexpected(file.error());
    }
    auto size = (*file)->size();
    if (!size) {
      return std::unexpected(size.error());
    }
    std::array<std::byte, kSegHeaderLen> header_bytes{};
    if (*size < header_bytes.size()) {
      return make_error(Code::kCorruption, "segment=" + path + ": short WAL segment header");
    }
    if (auto status = read_exact(**file, 0, header_bytes); !status.ok()) {
      return std::unexpected(status);
    }
    const auto header = decode_segment_header(header_bytes);
    if (!header || header->first_seq != first_seq || header->epoch != expect_epoch ||
        header->store_uuid != uuid) {
      return make_error(Code::kCorruption, "segment=" + path + ": invalid WAL segment header");
    }

    uint64_t offset = kSegHeaderLen;
    while (offset < *size) {
      const auto record =
          read_record(**file, offset, *size - offset, RecordPosition{.epoch = expect_epoch, .seq = next_seq},
                      max_record, record_bytes);
      if (!record) {
        return std::unexpected(record.error());
      }
      if (record->outcome == DecodeOutcome::kNeedMore && final) {
        result.torn_tail = true;
        result.truncate_file = true;
        break;
      }
      if (record->outcome != DecodeOutcome::kOk) {
        return make_error(Code::kCorruption, "segment=" + path + ": invalid WAL record");
      }
      if (auto status = visitor(record->hdr, record->payload); !status.ok()) {
        return std::unexpected(status);
      }
      offset += record->consumed;
      ++next_seq;
    }
    if (final) {
      result.active_path = path;
      result.active_first_seq = first_seq;
      result.truncate_at = offset;
    }
  }
  return result;
}

Result<ReplayResult> read_segments(fs::Fs& fs, const std::string& dir, uint64_t from_seq,
                                   uint64_t expect_epoch, const std::array<std::byte, 16>& uuid,
                                   uint32_t max_record) {
  std::vector<ReplayItem> items;
  auto result = for_each_record(fs, dir, from_seq, expect_epoch, uuid, max_record,
                                [&items](const RecordHeader& header, std::string_view payload) {
                                  items.push_back({header, std::string(payload)});
                                  return Status{};
                                });
  if (result) {
    result->items = std::move(items);
  }
  return result;
}

}
