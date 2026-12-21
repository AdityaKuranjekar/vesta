// arena: bounded counting memory resource for tenant cache allocations
#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>

namespace vesta::cache::detail {

std::size_t allocation_charge(std::size_t bytes, std::size_t alignment) {
  const auto overhead = std::max(std::size_t{16}, alignment);
  if (bytes > std::numeric_limits<std::size_t>::max() - overhead) {
    throw std::bad_alloc();
  }
  return bytes + overhead;
}

class Arena final : public std::pmr::memory_resource {
 public:
  explicit Arena(uint64_t quota) : quota_(quota) {}

  uint64_t occupied() const { return occupied_; }

 private:
  void* do_allocate(std::size_t bytes, std::size_t alignment) override {
    const auto charge = allocation_charge(bytes, alignment);
    if (charge > quota_ - occupied_) {
      throw std::bad_alloc();
    }
    auto* base = static_cast<std::byte*>(std::pmr::new_delete_resource()->allocate(charge, alignment));
    occupied_ += charge;
    return base + (charge - bytes);
  }

  void do_deallocate(void* ptr, std::size_t bytes, std::size_t alignment) override {
    const auto charge = allocation_charge(bytes, alignment);
    auto* base = static_cast<std::byte*>(ptr) - (charge - bytes);
    std::pmr::new_delete_resource()->deallocate(base, charge, alignment);
    occupied_ -= charge;
  }

  bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }

  uint64_t quota_;
  uint64_t occupied_ = 0;
};

std::unique_ptr<std::pmr::memory_resource> make_arena(uint64_t quota) {
  return std::make_unique<Arena>(quota);
}

uint64_t occupied(const std::pmr::memory_resource& arena) {
  return static_cast<const Arena&>(arena).occupied();
}

}
