#include "vesta/common/status.h"

#include <stdexcept>
#include <string>

namespace vesta {

std::string_view code_name(Code code) {
  switch (code) {
    case Code::kOk:
      return "OK";
    case Code::kInvalidArgument:
      return "INVALID_ARGUMENT";
    case Code::kNotFound:
      return "NOT_FOUND";
    case Code::kAlreadyExists:
      return "ALREADY_EXISTS";
    case Code::kVersionConflict:
      return "VERSION_CONFLICT";
    case Code::kOpIdReused:
      return "OP_ID_REUSED";
    case Code::kLimitExceeded:
      return "LIMIT_EXCEEDED";
    case Code::kBusy:
      return "BUSY";
    case Code::kUnavailable:
      return "UNAVAILABLE";
    case Code::kOutcomeUnknown:
      return "OUTCOME_UNKNOWN";
    case Code::kUnauthenticated:
      return "UNAUTHENTICATED";
    case Code::kFrameTooLarge:
      return "FRAME_TOO_LARGE";
    case Code::kBadFrame:
      return "BAD_FRAME";
    case Code::kUnsupportedVersion:
      return "UNSUPPORTED_VERSION";
    case Code::kCorruption:
      return "CORRUPTION";
    case Code::kIoError:
      return "IO_ERROR";
  }
  return "UNKNOWN";
}

void unimplemented(const char* what) {
  throw std::logic_error(std::string("unimplemented: ") + what);
}

}  // namespace vesta
