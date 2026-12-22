// frame: big-endian length-prefixed wire frame codec
// SPEC: spec.md#client-wire-protocol-v1
#include "vesta/net/frame.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace vesta::net {
namespace {

uint32_t read_be32(std::span<const std::byte> s) {
  return (static_cast<uint32_t>(std::to_integer<uint8_t>(s[0])) << 24U) |
         (static_cast<uint32_t>(std::to_integer<uint8_t>(s[1])) << 16U) |
         (static_cast<uint32_t>(std::to_integer<uint8_t>(s[2])) << 8U) |
         static_cast<uint32_t>(std::to_integer<uint8_t>(s[3]));
}

uint64_t read_be64(std::span<const std::byte> s) {
  uint64_t v = 0;
  for (size_t i = 0; i < 8; ++i) {
    v = (v << 8U) | static_cast<uint64_t>(std::to_integer<uint8_t>(s[i]));
  }
  return v;
}

void write_be32(std::vector<std::byte>& out, uint32_t v) {
  out.push_back(static_cast<std::byte>((v >> 24U) & 0xFFU));
  out.push_back(static_cast<std::byte>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::byte>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::byte>(v & 0xFFU));
}

void write_be64(std::vector<std::byte>& out, uint64_t v) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    out.push_back(static_cast<std::byte>((v >> static_cast<unsigned>(shift)) & 0xFFU));
  }
}

}  // namespace

std::pair<FrameStatus, Frame> parse_frame(std::span<const std::byte> buf, size_t max_body,
                                          size_t* consumed) {
  if (consumed != nullptr) {
    *consumed = 0;
  }
  Frame frame{};
  if (buf.size() < kFrameHeaderLen) {
    return {FrameStatus::kNeedMore, std::move(frame)};
  }

  const uint32_t body_len = read_be32(buf.subspan(0, 4));
  frame.version = std::to_integer<uint8_t>(buf[4]);
  frame.kind = std::to_integer<uint8_t>(buf[5]);
  frame.request_id = read_be64(buf.subspan(6, 8));

  if (frame.version != kProtocolVersion) {
    return {FrameStatus::kUnsupported, std::move(frame)};
  }
  if (frame.kind != kKindRequest && frame.kind != kKindResponse) {
    return {FrameStatus::kBad, std::move(frame)};
  }
  if (body_len == 0) {
    return {FrameStatus::kBad, std::move(frame)};
  }
  if (static_cast<size_t>(body_len) > max_body) {
    return {FrameStatus::kTooLarge, std::move(frame)};
  }

  const size_t total = kFrameHeaderLen + static_cast<size_t>(body_len);
  if (buf.size() < total) {
    return {FrameStatus::kNeedMore, std::move(frame)};
  }

  frame.json.reserve(body_len);
  for (std::byte b : buf.subspan(kFrameHeaderLen, body_len)) {
    frame.json.push_back(static_cast<char>(std::to_integer<unsigned char>(b)));
  }
  if (consumed != nullptr) {
    *consumed = total;
  }
  return {FrameStatus::kOk, std::move(frame)};
}

std::vector<std::byte> encode_frame(const Frame& frame) {
  std::vector<std::byte> out;
  out.reserve(kFrameHeaderLen + frame.json.size());
  write_be32(out, static_cast<uint32_t>(frame.json.size()));
  out.push_back(static_cast<std::byte>(frame.version));
  out.push_back(static_cast<std::byte>(frame.kind));
  write_be64(out, frame.request_id);
  for (char ch : frame.json) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
  }
  return out;
}

}  // namespace vesta::net
