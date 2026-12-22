// clock: injectable wall and monotonic time sources
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace vesta {

inline constexpr int64_t kFakeClockStartMs = 1'000'000;
inline constexpr int64_t kMicrosPerMilli = 1000;

class Clock {
 public:
  virtual ~Clock() = default;
  Clock() = default;
  Clock(const Clock&) = default;
  Clock& operator=(const Clock&) = default;
  Clock(Clock&&) = default;
  Clock& operator=(Clock&&) = default;
  virtual int64_t now_ms() = 0;
  virtual int64_t steady_us() = 0;
};

class RealClock final : public Clock {
 public:
  int64_t now_ms() override {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
  }
  int64_t steady_us() override {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
};

class FakeClock final : public Clock {
 public:
  explicit FakeClock(int64_t start_ms = kFakeClockStartMs) : wall_ms_(start_ms), steady_us_(0) {}
  int64_t now_ms() override { return wall_ms_.load(); }
  int64_t steady_us() override { return steady_us_.load(); }
  void advance_ms(int64_t delta_ms) {
    wall_ms_.fetch_add(delta_ms);
    steady_us_.fetch_add(delta_ms * kMicrosPerMilli);
  }
  void advance_us(int64_t delta_us) { steady_us_.fetch_add(delta_us); }
  void set_wall_ms(int64_t delta_ms) { wall_ms_.store(delta_ms); }

 private:
  std::atomic<int64_t> wall_ms_;
  std::atomic<int64_t> steady_us_;
};

}  // namespace vesta
