// repro: seed parsing and gtest failure listener implementation
#include "support/repro.h"

#include <charconv>
#include <cstdlib>
#include <sstream>
#include <utility>

namespace vesta::test {

std::optional<uint64_t> parse_seed_value(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  uint64_t value = 0;
  const char* begin = text.data();
  const char* end = text.data() + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value, 10);
  if (ec != std::errc{} || ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::optional<uint64_t> parse_seed_from_args(int argc, const char* const* argv) {
  constexpr std::string_view kPrefix = "--seed=";
  for (int i = 1; i < argc; ++i) {
    if (argv[i] == nullptr) {
      continue;
    }
    const std::string_view arg(argv[i]);
    if (arg.starts_with(kPrefix)) {
      return parse_seed_value(arg.substr(kPrefix.size()));
    }
    if (arg == "--seed" && i + 1 < argc && argv[i + 1] != nullptr) {
      return parse_seed_value(argv[i + 1]);
    }
  }
  return std::nullopt;
}

std::optional<uint64_t> parse_seed_from_env(const char* env_name) {
  if (env_name == nullptr) {
    return std::nullopt;
  }
  const char* raw = std::getenv(env_name);
  if (raw == nullptr) {
    return std::nullopt;
  }
  return parse_seed_value(raw);
}

uint64_t resolve_seed(int argc, const char* const* argv, uint64_t default_seed) {
  if (const auto from_args = parse_seed_from_args(argc, argv); from_args.has_value()) {
    return *from_args;
  }
  if (const auto from_env = parse_seed_from_env(); from_env.has_value()) {
    return *from_env;
  }
  return default_seed;
}

uint64_t current_seed(uint64_t default_seed) {
  if (const auto from_env = parse_seed_from_env(); from_env.has_value()) {
    return *from_env;
  }
  return default_seed;
}

std::string detect_preset() {
  if (const char* env = std::getenv("VESTA_PRESET"); env != nullptr && env[0] != '\0') {
    return env;
  }
#if defined(__SANITIZE_ADDRESS__)
  return "asan";
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
  return "asan";
#elif __has_feature(thread_sanitizer)
  return "tsan";
#else
  return "debug";
#endif
#elif defined(__SANITIZE_THREAD__)
  return "tsan";
#else
  return "debug";
#endif
}

std::string format_repro_line(std::string_view preset, std::string_view test_name, uint64_t seed) {
  std::ostringstream oss;
  oss << "REPRO: ctest --preset " << preset << " -R '" << test_name << "' -- --seed=" << seed;
  return oss.str();
}

ReproGuard::ReproGuard(uint64_t seed, std::string preset, std::string test_name, std::ostream* out)
    : seed_(seed),
      preset_(std::move(preset)),
      test_name_(std::move(test_name)),
      out_(out != nullptr ? out : &std::cerr),
      listener_(this) {
  if (test_name_.empty()) {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    if (info != nullptr) {
      test_name_ = std::string(info->test_suite_name()) + "." + info->name();
    } else {
      test_name_ = "unknown";
    }
  }
  ::testing::UnitTest::GetInstance()->listeners().Append(&listener_);
}

ReproGuard::~ReproGuard() { ::testing::UnitTest::GetInstance()->listeners().Release(&listener_); }

std::string ReproGuard::repro_line() const { return format_repro_line(preset_, test_name_, seed_); }

void ReproGuard::Listener::OnTestPartResult(const ::testing::TestPartResult& result) {
  if (result.failed()) {
    owner_->emit_once();
  }
}

void ReproGuard::emit_once() {
  if (!emitted_) {
    emitted_ = true;
    (*out_) << repro_line() << '\n';
  }
}

}  // namespace vesta::test
