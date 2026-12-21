// clock: injectable wall and monotonic time sources
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace vesta {

class Clock {
 public:
  virtual ~Clock() = default;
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
  explicit FakeClock(int64_t start_ms = 1'000'000) : wall_ms_(start_ms), steady_us_(0) {}
  int64_t now_ms() override { return wall_ms_.load(); }
  int64_t steady_us() override { return steady_us_.load(); }
  void advance_ms(int64_t ms) {
    wall_ms_.fetch_add(ms);
    steady_us_.fetch_add(ms * 1000);
  }
  void advance_us(int64_t us) { steady_us_.fetch_add(us); }
  void set_wall_ms(int64_t ms) { wall_ms_.store(ms); }

 private:
  std::atomic<int64_t> wall_ms_;
  std::atomic<int64_t> steady_us_;
};

}  // namespace vesta
