// status: error codes and the Result alias
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace vesta {

enum class Code : uint8_t {
  kOk,
  kInvalidArgument,
  kNotFound,
  kAlreadyExists,
  kVersionConflict,
  kOpIdReused,
  kLimitExceeded,
  kBusy,
  kUnavailable,
  kOutcomeUnknown,
  kUnauthenticated,
  kFrameTooLarge,
  kBadFrame,
  kUnsupportedVersion,
  kCorruption,
  kIoError
};

struct [[nodiscard]] Status {
  Code code = Code::kOk;
  std::string msg;
  uint64_t current_version = 0;
  [[nodiscard]] bool ok() const { return code == Code::kOk; }
};

template <class T>
using Result = std::expected<T, Status>;

[[nodiscard]] std::string_view code_name(Code code);

[[nodiscard]] inline Status make_status(Code code, std::string msg = {},
                                        uint64_t current_version = 0) {
  return Status{.code = code, .msg = std::move(msg), .current_version = current_version};
}

[[nodiscard]] inline std::unexpected<Status> make_error(Code code, std::string msg = {},
                                                        uint64_t current_version = 0) {
  return std::unexpected<Status>(
      Status{.code = code, .msg = std::move(msg), .current_version = current_version});
}

[[noreturn]] void unimplemented(const char* what);

}  // namespace vesta
