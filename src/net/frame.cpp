// frame: stub until T053
#include "vesta/net/frame.h"

#include "vesta/common/status.h"

namespace vesta::net {

std::pair<FrameStatus, Frame> parse_frame(std::span<const std::byte>, size_t, size_t*) {
  unimplemented("parse_frame");
}

std::vector<std::byte> encode_frame(const Frame&) { unimplemented("encode_frame"); }

}  // namespace vesta::net
