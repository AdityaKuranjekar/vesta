// frame_fuzz: libFuzzer target for length-prefixed wire frame parsing
#include <cstddef>
#include <cstdint>
#include <span>

#include "vesta/net/frame.h"

namespace {

constexpr size_t kMaxFuzzBody = 1U << 20;

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const std::byte> bytes = std::as_bytes(std::span<const uint8_t>(data, size));

  std::span<const std::byte> remaining = bytes;
  while (!remaining.empty()) {
    size_t consumed = 0;
    const auto [status, frame] = vesta::net::parse_frame(remaining, kMaxFuzzBody, &consumed);
    if (status == vesta::net::FrameStatus::kOk) {
      const auto reencoded = vesta::net::encode_frame(frame);
      (void)reencoded.size();
    }
    if (status != vesta::net::FrameStatus::kOk || consumed == 0 || consumed > remaining.size()) {
      break;
    }
    remaining = remaining.subspan(consumed);
  }
  return 0;
}
