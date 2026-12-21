// wal_fuzz: libFuzzer target for WAL segment header and record decoding
#include <cstddef>
#include <cstdint>
#include <span>

#include "vesta/wal/format.h"

namespace {

constexpr uint32_t kMaxFuzzRecord = 1U << 20;

void fuzz_record_stream(std::span<const std::byte> input, bool at_eof) {
  std::span<const std::byte> remaining = input;
  while (!remaining.empty()) {
    const vesta::wal::Decoded decoded =
        vesta::wal::decode_record(remaining, at_eof, kMaxFuzzRecord);
    if (decoded.outcome != vesta::wal::DecodeOutcome::kOk || decoded.consumed == 0 ||
        decoded.consumed > remaining.size()) {
      break;
    }
    remaining = remaining.subspan(decoded.consumed);
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const std::byte> bytes = std::as_bytes(std::span<const uint8_t>(data, size));

  const auto seg_hdr = vesta::wal::decode_segment_header(bytes);
  if (seg_hdr.has_value() && bytes.size() > vesta::wal::kSegHeaderLen) {
    fuzz_record_stream(bytes.subspan(vesta::wal::kSegHeaderLen), true);
  }

  fuzz_record_stream(bytes, true);
  const auto mid = vesta::wal::decode_record(bytes, false, kMaxFuzzRecord);
  (void)mid.outcome;
  return 0;
}
