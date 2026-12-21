// net_codec_test: golden frame, strict JSON, u64 string and base64 tests
// SPEC: spec.md#client-wire-protocol-v1
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vesta/net/frame.h"
#include "vesta/net/json.h"

namespace vesta::net {
namespace {

std::vector<std::byte> to_bytes(std::span<const uint8_t> raw) {
  std::vector<std::byte> out;
  out.reserve(raw.size());
  for (uint8_t b : raw) {
    out.push_back(static_cast<std::byte>(b));
  }
  return out;
}

std::vector<std::byte> str_bytes(std::string_view s) {
  std::vector<std::byte> out;
  out.reserve(s.size());
  for (char c : s) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
  }
  return out;
}

std::vector<std::byte> make_golden_frame(uint8_t version, uint8_t kind, uint64_t req_id,
                                         std::string_view body) {
  const uint32_t len = static_cast<uint32_t>(body.size());
  std::vector<uint8_t> raw = {
      static_cast<uint8_t>((len >> 24U) & 0xFFU),
      static_cast<uint8_t>((len >> 16U) & 0xFFU),
      static_cast<uint8_t>((len >> 8U) & 0xFFU),
      static_cast<uint8_t>(len & 0xFFU),
      version,
      kind,
      static_cast<uint8_t>((req_id >> 56U) & 0xFFU),
      static_cast<uint8_t>((req_id >> 48U) & 0xFFU),
      static_cast<uint8_t>((req_id >> 40U) & 0xFFU),
      static_cast<uint8_t>((req_id >> 32U) & 0xFFU),
      static_cast<uint8_t>((req_id >> 24U) & 0xFFU),
      static_cast<uint8_t>((req_id >> 16U) & 0xFFU),
      static_cast<uint8_t>((req_id >> 8U) & 0xFFU),
      static_cast<uint8_t>(req_id & 0xFFU),
  };
  for (char c : body) {
    raw.push_back(static_cast<uint8_t>(static_cast<unsigned char>(c)));
  }
  return to_bytes(raw);
}

TEST(INV_7, GoldenFrames) {
  const std::string auth_json = R"({"op":"AUTH","tenant_id":"t1","token":"secret"})";
  const std::vector<std::byte> auth_wire =
      make_golden_frame(kProtocolVersion, kKindRequest, 0x0102030405060708ULL, auth_json);

  const Frame auth_frame{kProtocolVersion, kKindRequest, 0x0102030405060708ULL, auth_json};
  EXPECT_EQ(encode_frame(auth_frame), auth_wire);

  size_t consumed = 999;
  auto [st1, parsed1] = parse_frame(auth_wire, 1024, &consumed);
  EXPECT_EQ(st1, FrameStatus::kOk);
  EXPECT_EQ(consumed, auth_wire.size());
  EXPECT_EQ(parsed1.version, kProtocolVersion);
  EXPECT_EQ(parsed1.kind, kKindRequest);
  EXPECT_EQ(parsed1.request_id, 0x0102030405060708ULL);
  EXPECT_EQ(parsed1.json, auth_json);

  const std::string err_json =
      R"({"status":"VERSION_CONFLICT","current_version":"7","message":"mismatch"})";
  const std::vector<std::byte> err_wire =
      make_golden_frame(kProtocolVersion, kKindResponse, 42ULL, err_json);
  EXPECT_EQ(encode_frame(Frame{kProtocolVersion, kKindResponse, 42ULL, err_json}), err_wire);

  std::vector<std::byte> two_frames = auth_wire;
  two_frames.insert(two_frames.end(), err_wire.begin(), err_wire.end());
  auto [st_a, frame_a] = parse_frame(two_frames, 1024, &consumed);
  EXPECT_EQ(st_a, FrameStatus::kOk);
  EXPECT_EQ(consumed, auth_wire.size());
  EXPECT_EQ(frame_a.request_id, 0x0102030405060708ULL);

  auto [st_b, frame_b] = parse_frame(std::span(two_frames).subspan(consumed), 1024, &consumed);
  EXPECT_EQ(st_b, FrameStatus::kOk);
  EXPECT_EQ(consumed, err_wire.size());
  EXPECT_EQ(frame_b.kind, kKindResponse);
  EXPECT_EQ(frame_b.request_id, 42ULL);
  EXPECT_EQ(frame_b.json, err_json);

  auto [st_null, frame_null] = parse_frame(err_wire, 1024, nullptr);
  EXPECT_EQ(st_null, FrameStatus::kOk);
  EXPECT_EQ(frame_null.request_id, 42ULL);

  auto [st_short_hdr, frame_short_hdr] =
      parse_frame(std::span(auth_wire).first(kFrameHeaderLen - 1), 1024, &consumed);
  EXPECT_EQ(st_short_hdr, FrameStatus::kNeedMore);
  EXPECT_EQ(consumed, 0U);
  EXPECT_EQ(frame_short_hdr.request_id, 0U);

  auto [st_short_body, frame_short_body] =
      parse_frame(std::span(auth_wire).first(auth_wire.size() - 1), 1024, &consumed);
  EXPECT_EQ(st_short_body, FrameStatus::kNeedMore);
  EXPECT_EQ(consumed, 0U);
  EXPECT_EQ(frame_short_body.request_id, 0x0102030405060708ULL);

  auto [st_large, frame_large] =
      parse_frame(std::span(auth_wire).first(kFrameHeaderLen), auth_json.size() - 1, &consumed);
  EXPECT_EQ(st_large, FrameStatus::kTooLarge);
  EXPECT_EQ(consumed, 0U);
  EXPECT_EQ(frame_large.request_id, 0x0102030405060708ULL);

  const std::vector<std::byte> bad_ver = make_golden_frame(2, kKindRequest, 99ULL, "{}");
  auto [st_ver, frame_ver] = parse_frame(bad_ver, 1024, &consumed);
  EXPECT_EQ(st_ver, FrameStatus::kUnsupported);
  EXPECT_EQ(frame_ver.request_id, 99ULL);

  for (uint8_t bad_kind : {uint8_t{0}, uint8_t{3}, uint8_t{255}}) {
    const std::vector<std::byte> bad = make_golden_frame(kProtocolVersion, bad_kind, 77ULL, "{}");
    auto [st_k, frame_k] = parse_frame(bad, 1024, &consumed);
    EXPECT_EQ(st_k, FrameStatus::kBad);
    EXPECT_EQ(frame_k.request_id, 77ULL);
  }

  const std::vector<std::byte> zero_body =
      make_golden_frame(kProtocolVersion, kKindRequest, 88ULL, "");
  auto [st_zero, frame_zero] = parse_frame(zero_body, 1024, &consumed);
  EXPECT_EQ(st_zero, FrameStatus::kBad);
  EXPECT_EQ(frame_zero.request_id, 88ULL);
}

TEST(INV_7, StrictJson) {
  const JsonLimits lim{};

  auto obj = parse_strict(
      R"({"n":null,"b":true,"f":false,"i":-42,"max":9223372036854775807,"min":-9223372036854775808,"s":"a\nb\tc\"\\\/\u0041\uD83D\uDE00","a":[1,2,{}]})",
      lim);
  ASSERT_TRUE(obj.has_value());
  EXPECT_EQ(obj->kind(), JsonValue::Kind::kObject);
  EXPECT_EQ(obj->fields().size(), 8U);
  ASSERT_NE(obj->get("n"), nullptr);
  EXPECT_EQ(obj->get("n")->kind(), JsonValue::Kind::kNull);
  EXPECT_TRUE(obj->get("b")->as_bool());
  EXPECT_FALSE(obj->get("f")->as_bool());
  EXPECT_EQ(obj->get("i")->as_int(), -42);
  EXPECT_EQ(obj->get("max")->as_int(), std::numeric_limits<int64_t>::max());
  EXPECT_EQ(obj->get("min")->as_int(), std::numeric_limits<int64_t>::min());
  EXPECT_EQ(obj->get("s")->as_string(), std::string("a\nb\tc\"\\/A\xF0\x9F\x98\x80"));
  EXPECT_EQ(obj->get("a")->as_array().size(), 3U);
  EXPECT_EQ(obj->get("missing"), nullptr);

  for (std::string_view bad : {
           std::string_view{""},
           std::string_view{"   "},
           std::string_view{"1.0"},
           std::string_view{"0.5"},
           std::string_view{"1e5"},
           std::string_view{"1E-2"},
           std::string_view{"01"},
           std::string_view{"-01"},
           std::string_view{"+1"},
           std::string_view{"9223372036854775808"},
           std::string_view{"-9223372036854775809"},
           std::string_view{R"({"a":1,"a":2})"},
           std::string_view{R"({"a":1,"\u0061":2})"},
           std::string_view{R"({"a":1,})"},
           std::string_view{"[1,]"},
           std::string_view{"{}{}"},
           std::string_view{"true false"},
           std::string_view{R"("\x20")"},
           std::string_view{R"("\uD800")"},
           std::string_view{R"("\uDC00")"},
           std::string_view{R"("\uD800\u0041")"},
           std::string_view{R"("\uD800\uD801")"},
           std::string_view{"\"a\nb\""},
           std::string_view{"\"a\tb\""},
           std::string_view{"\"\xC0\xAF\""},
           std::string_view{"\"\xE0\x80\xAF\""},
           std::string_view{"\"\xF0\x80\x80\xAF\""},
           std::string_view{"\"\xED\xA0\x80\""},
           std::string_view{"\"\xED\xBF\xBF\""},
           std::string_view{"\"\xF4\x90\x80\x80\""},
           std::string_view{"\"\x80\""},
           std::string_view{"\"\xC2\""},
       }) {
    EXPECT_FALSE(parse_strict(bad, lim).has_value()) << bad;
  }
  std::string raw_nul = "\"a";
  raw_nul.push_back('\0');
  raw_nul += "b\"";
  EXPECT_FALSE(parse_strict(raw_nul, lim).has_value());

  JsonLimits small_lim;
  small_lim.max_depth = 2;
  small_lim.max_string_bytes = 4;
  small_lim.max_total_bytes = 16;
  EXPECT_TRUE(parse_strict(R"({"a":[1]})", small_lim).has_value());
  EXPECT_FALSE(parse_strict(R"({"a":[{}]})", small_lim).has_value());
  EXPECT_TRUE(parse_strict(R"("abcd")", small_lim).has_value());
  EXPECT_FALSE(parse_strict(R"("abcde")", small_lim).has_value());
  EXPECT_FALSE(parse_strict(R"({"aaaaaaaaaaaa":1})", small_lim).has_value());

  const std::array<FieldSpec, 2> schema = {{
      {"id", JsonValue::Kind::kString, true},
      {"count", JsonValue::Kind::kInt, false},
  }};
  auto ok_both = parse_strict(R"({"id":"x","count":3})", lim);
  ASSERT_TRUE(ok_both.has_value());
  EXPECT_TRUE(check_fields(*ok_both, schema).ok());

  auto ok_req = parse_strict(R"({"id":"x"})", lim);
  ASSERT_TRUE(ok_req.has_value());
  EXPECT_TRUE(check_fields(*ok_req, schema).ok());

  auto bad_unknown = parse_strict(R"({"id":"x","extra":1})", lim);
  ASSERT_TRUE(bad_unknown.has_value());
  EXPECT_EQ(check_fields(*bad_unknown, schema).code, Code::kInvalidArgument);

  auto bad_missing = parse_strict(R"({"count":1})", lim);
  ASSERT_TRUE(bad_missing.has_value());
  EXPECT_EQ(check_fields(*bad_missing, schema).code, Code::kInvalidArgument);

  auto bad_type = parse_strict(R"({"id":123})", lim);
  ASSERT_TRUE(bad_type.has_value());
  EXPECT_EQ(check_fields(*bad_type, schema).code, Code::kInvalidArgument);

  EXPECT_EQ(check_fields(JsonValue::make_array({}), schema).code, Code::kInvalidArgument);

  auto u64_zero = JsonValue::make_string("0").as_u64_string();
  ASSERT_TRUE(u64_zero.has_value());
  EXPECT_EQ(*u64_zero, 0ULL);

  auto u64_max = JsonValue::make_string("18446744073709551615").as_u64_string();
  ASSERT_TRUE(u64_max.has_value());
  EXPECT_EQ(*u64_max, std::numeric_limits<uint64_t>::max());

  for (std::string_view bad_u64 :
       {"", "00", "01", "-1", "+1", "18446744073709551616", "1a", " 1"}) {
    EXPECT_FALSE(JsonValue::make_string(std::string(bad_u64)).as_u64_string().has_value())
        << bad_u64;
  }
  EXPECT_FALSE(JsonValue::make_int(5).as_u64_string().has_value());

  const std::array<std::pair<std::string_view, std::string_view>, 7> b64_vectors = {{
      {"", ""},
      {"f", "Zg=="},
      {"fo", "Zm8="},
      {"foo", "Zm9v"},
      {"foob", "Zm9vYg=="},
      {"fooba", "Zm9vYmE="},
      {"foobar", "Zm9vYmFy"},
  }};
  for (const auto& [plain, encoded] : b64_vectors) {
    const auto raw = str_bytes(plain);
    EXPECT_EQ(base64_encode(raw), encoded);
    auto dec = base64_decode(encoded);
    ASSERT_TRUE(dec.has_value());
    EXPECT_EQ(*dec, raw);
  }

  std::vector<std::byte> all_bytes(256);
  for (size_t i = 0; i < 256; ++i) {
    all_bytes[i] = static_cast<std::byte>(i);
  }
  const std::string enc_all = base64_encode(all_bytes);
  auto dec_all = JsonValue::make_string(enc_all).as_bytes();
  ASSERT_TRUE(dec_all.has_value());
  EXPECT_EQ(*dec_all, all_bytes);

  for (std::string_view bad_b64 :
       {"Zg", "Zg=", "A===", "====", "AB==", "AAB=", "Zm9v\n", "Zm-v", "Zm_v", "AA=A"}) {
    EXPECT_FALSE(base64_decode(bad_b64).has_value()) << bad_b64;
  }
  EXPECT_FALSE(JsonValue::make_int(0).as_bytes().has_value());

  std::string special = "hi\"\\\b\f\n\r\t";
  special.push_back('\x01');
  special += "ok";
  const std::string quoted = json_quote(special);
  auto unquoted = parse_strict(quoted, lim);
  ASSERT_TRUE(unquoted.has_value());
  EXPECT_EQ(unquoted->as_string(), special);
}

}  // namespace
}  // namespace vesta::net
