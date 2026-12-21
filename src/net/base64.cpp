// base64: padded canonical standard base64 codec
// SPEC: spec.md#client-wire-protocol-v1
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vesta/net/json.h"

namespace vesta::net {
namespace {

constexpr std::string_view kAlphabet =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int decode_char(char c) {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return 26 + (c - 'a');
  }
  if (c >= '0' && c <= '9') {
    return 52 + (c - '0');
  }
  if (c == '+') {
    return 62;
  }
  if (c == '/') {
    return 63;
  }
  return -1;
}

Status decode_final_quantum(std::string_view q, std::vector<std::byte>& out) {
  const int v0 = decode_char(q[0]);
  const int v1 = decode_char(q[1]);
  if (v0 < 0 || v1 < 0) {
    return make_status(Code::kInvalidArgument, "invalid base64 character");
  }
  if (q[2] == '=' && q[3] == '=') {
    if ((v1 & 0x0F) != 0) {
      return make_status(Code::kInvalidArgument, "non-canonical base64 padding");
    }
    out.push_back(static_cast<std::byte>((v0 << 2) | (v1 >> 4)));
    return Status{};
  }
  const int v2 = decode_char(q[2]);
  if (v2 < 0) {
    return make_status(Code::kInvalidArgument, "invalid base64 character");
  }
  if (q[3] == '=') {
    if ((v2 & 0x03) != 0) {
      return make_status(Code::kInvalidArgument, "non-canonical base64 padding");
    }
    out.push_back(static_cast<std::byte>((v0 << 2) | (v1 >> 4)));
    out.push_back(static_cast<std::byte>(((v1 & 0x0F) << 4) | (v2 >> 2)));
    return Status{};
  }
  const int v3 = decode_char(q[3]);
  if (v3 < 0) {
    return make_status(Code::kInvalidArgument, "invalid base64 character");
  }
  out.push_back(static_cast<std::byte>((v0 << 2) | (v1 >> 4)));
  out.push_back(static_cast<std::byte>(((v1 & 0x0F) << 4) | (v2 >> 2)));
  out.push_back(static_cast<std::byte>(((v2 & 0x03) << 6) | v3));
  return Status{};
}

}  // namespace

std::string base64_encode(std::span<const std::byte> data) {
  if (data.empty()) {
    return {};
  }
  std::string out;
  out.reserve(((data.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 3 <= data.size()) {
    const uint32_t b0 = std::to_integer<uint8_t>(data[i]);
    const uint32_t b1 = std::to_integer<uint8_t>(data[i + 1]);
    const uint32_t b2 = std::to_integer<uint8_t>(data[i + 2]);
    const uint32_t triple = (b0 << 16U) | (b1 << 8U) | b2;
    out.push_back(kAlphabet[(triple >> 18U) & 0x3FU]);
    out.push_back(kAlphabet[(triple >> 12U) & 0x3FU]);
    out.push_back(kAlphabet[(triple >> 6U) & 0x3FU]);
    out.push_back(kAlphabet[triple & 0x3FU]);
    i += 3;
  }
  const size_t rem = data.size() - i;
  if (rem == 1) {
    const uint32_t b0 = std::to_integer<uint8_t>(data[i]);
    out.push_back(kAlphabet[(b0 >> 2U) & 0x3FU]);
    out.push_back(kAlphabet[(b0 & 0x03U) << 4U]);
    out.push_back('=');
    out.push_back('=');
  } else if (rem == 2) {
    const uint32_t b0 = std::to_integer<uint8_t>(data[i]);
    const uint32_t b1 = std::to_integer<uint8_t>(data[i + 1]);
    out.push_back(kAlphabet[(b0 >> 2U) & 0x3FU]);
    out.push_back(kAlphabet[((b0 & 0x03U) << 4U) | (b1 >> 4U)]);
    out.push_back(kAlphabet[(b1 & 0x0FU) << 2U]);
    out.push_back('=');
  }
  return out;
}

Result<std::vector<std::byte>> base64_decode(std::string_view text) {
  if (text.empty()) {
    return std::vector<std::byte>{};
  }
  if ((text.size() % 4) != 0) {
    return make_error(Code::kInvalidArgument, "invalid base64 length");
  }
  std::vector<std::byte> out;
  out.reserve((text.size() / 4) * 3);
  const size_t full_end = text.size() - 4;
  for (size_t i = 0; i < full_end; i += 4) {
    const int v0 = decode_char(text[i]);
    const int v1 = decode_char(text[i + 1]);
    const int v2 = decode_char(text[i + 2]);
    const int v3 = decode_char(text[i + 3]);
    if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) {
      return make_error(Code::kInvalidArgument, "invalid base64 character");
    }
    out.push_back(static_cast<std::byte>((v0 << 2) | (v1 >> 4)));
    out.push_back(static_cast<std::byte>(((v1 & 0x0F) << 4) | (v2 >> 2)));
    out.push_back(static_cast<std::byte>(((v2 & 0x03) << 6) | v3));
  }
  const Status st = decode_final_quantum(text.substr(full_end, 4), out);
  if (!st.ok()) {
    return std::unexpected(st);
  }
  return out;
}

}  // namespace vesta::net
