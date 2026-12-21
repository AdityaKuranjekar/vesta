// frame: length-prefixed wire frame codec
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace vesta::net {

inline constexpr size_t kFrameHeaderLen = 14;
inline constexpr uint8_t kProtocolVersion = 1;
inline constexpr uint8_t kKindRequest = 1;
inline constexpr uint8_t kKindResponse = 2;

struct Frame {
  uint8_t version = kProtocolVersion;
  uint8_t kind = kKindRequest;
  uint64_t request_id = 0;
  std::string json;
};

enum class FrameStatus : uint8_t { kOk, kNeedMore, kTooLarge, kBad, kUnsupported };

[[nodiscard]] std::pair<FrameStatus, Frame> parse_frame(std::span<const std::byte> buf,
                                                        size_t max_body, size_t* consumed);
[[nodiscard]] std::vector<std::byte> encode_frame(const Frame& frame);

}  // namespace vesta::net
