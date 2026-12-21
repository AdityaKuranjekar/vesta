// lru: evict the least recently used entry
#include "vesta/cache/cache.h"

#include <list>

namespace vesta::cache {
namespace {

class Lru final : public CachePolicy {
  using Order = std::list<Key>;

  struct Tenant {
    Order order;
    std::map<Key, Order::iterator> entries;
  };

 public:
  void on_insert(const Key& key, uint64_t, double) override {
    auto& tenant = tenants_[key.tenant];
    auto [entry, inserted] = tenant.entries.try_emplace(key);
    if (inserted) {
      try {
        tenant.order.push_front(key);
      } catch (...) {
        tenant.entries.erase(entry);
        throw;
      }
      entry->second = tenant.order.begin();
    } else {
      tenant.order.splice(tenant.order.begin(), tenant.order, entry->second);
    }
  }

  void on_hit(const Key& key) override {
    auto tenant = tenants_.find(key.tenant);
    if (tenant == tenants_.end()) return;
    auto& [order, entries] = tenant->second;
    auto entry = entries.find(key);
    if (entry != entries.end()) order.splice(order.begin(), order, entry->second);
  }

  void on_hint(const std::string&, const std::string&, Hint, int64_t) override {}

  std::optional<Key> victim(const std::string& tenant, int64_t) override {
    auto found = tenants_.find(tenant);
    if (found == tenants_.end() || found->second.order.empty()) return std::nullopt;
    return found->second.order.back();
  }

  void on_erase(const Key& key) override {
    auto tenant = tenants_.find(key.tenant);
    if (tenant == tenants_.end()) return;
    auto& [order, entries] = tenant->second;
    auto entry = entries.find(key);
    if (entry == entries.end()) return;
    order.erase(entry->second);
    entries.erase(entry);
    if (entries.empty()) tenants_.erase(tenant);
  }

 private:
  std::map<std::string, Tenant> tenants_;
};

}

std::unique_ptr<CachePolicy> make_lru() { return std::make_unique<Lru>(); }

}
