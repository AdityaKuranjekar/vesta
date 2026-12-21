// repro: seeded test reproducer command and gtest failure listener
#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <iostream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

namespace vesta::test {

[[nodiscard]] std::optional<uint64_t> parse_seed_value(std::string_view text);
[[nodiscard]] std::optional<uint64_t> parse_seed_from_args(int argc, const char* const* argv);
[[nodiscard]] std::optional<uint64_t> parse_seed_from_env(const char* env_name = "VESTA_SEED");
[[nodiscard]] uint64_t resolve_seed(int argc, const char* const* argv, uint64_t default_seed = 1);
[[nodiscard]] uint64_t current_seed(uint64_t default_seed = 1);
[[nodiscard]] std::string detect_preset();
[[nodiscard]] std::string format_repro_line(std::string_view preset, std::string_view test_name,
                                            uint64_t seed);

class ReproGuard {
 public:
  explicit ReproGuard(uint64_t seed, std::string preset = detect_preset(),
                      std::string test_name = {}, std::ostream* out = &std::cerr);
  ~ReproGuard();

  ReproGuard(const ReproGuard&) = delete;
  ReproGuard& operator=(const ReproGuard&) = delete;
  ReproGuard(ReproGuard&&) = delete;
  ReproGuard& operator=(ReproGuard&&) = delete;

  [[nodiscard]] std::string repro_line() const;
  [[nodiscard]] ::testing::EmptyTestEventListener& listener() { return listener_; }

 private:
  class Listener final : public ::testing::EmptyTestEventListener {
   public:
    explicit Listener(ReproGuard* owner) : owner_(owner) {}
    void OnTestPartResult(const ::testing::TestPartResult& result) override;

   private:
    ReproGuard* owner_;
  };

  void emit_once();

  uint64_t seed_ = 1;
  std::string preset_;
  std::string test_name_;
  std::ostream* out_ = &std::cerr;
  bool emitted_ = false;
  Listener listener_;
};

}  // namespace vesta::test
