// gdsf: evict by size-adjusted frequency and retrieval cost
#include "vesta/cache/cache.h"

#include <algorithm>
#include <set>

namespace vesta::cache {
namespace {

class Gdsf final : public CachePolicy {
  using Scores = std::set<std::pair<double, Key>>;

  struct Entry {
    unsigned frequency;
    uint64_t charged;
    double cost;
    Scores::iterator score;
  };

  struct Tenant {
    double clock = 0.0;
    Scores scores;
    std::map<Key, Entry> entries;
  };

 public:
  void on_insert(const Key& key, uint64_t charged, double cost) override {
    auto& tenant = tenants_[key.tenant];
    auto [entry, inserted] = tenant.entries.try_emplace(
        key, Entry{1, std::max(uint64_t{1}, charged), cost, {}});
    if (!inserted) return;
    try {
      entry->second.score = tenant.scores.emplace(priority(tenant, entry->second), key).first;
    } catch (...) {
      tenant.entries.erase(entry);
      throw;
    }
  }

  void on_hit(const Key& key) override {
    auto tenant = tenants_.find(key.tenant);
    if (tenant == tenants_.end()) return;
    auto& state = tenant->second;
    auto found = state.entries.find(key);
    if (found == state.entries.end()) return;
    auto& entry = found->second;
    auto score = state.scores.extract(entry.score);
    entry.frequency = std::min(entry.frequency + 1, 256u);
    score.value().first = priority(state, entry);
    entry.score = state.scores.insert(std::move(score)).position;
  }

  void on_hint(const std::string&, const std::string&, Hint, int64_t) override {}

  std::optional<Key> victim(const std::string& tenant, int64_t) override {
    auto found = tenants_.find(tenant);
    if (found == tenants_.end() || found->second.scores.empty()) return std::nullopt;
    return found->second.scores.begin()->second;
  }

  void on_erase(const Key& key) override {
    auto tenant = tenants_.find(key.tenant);
    if (tenant == tenants_.end()) return;
    auto& state = tenant->second;
    auto found = state.entries.find(key);
    if (found == state.entries.end()) return;
    state.clock = std::max(state.clock, found->second.score->first);
    state.scores.erase(found->second.score);
    state.entries.erase(found);
  }

 private:
  static double priority(const Tenant& tenant, const Entry& entry) {
    return tenant.clock + entry.frequency * entry.cost / static_cast<double>(entry.charged);
  }

  std::map<std::string, Tenant> tenants_;
};

}

std::unique_ptr<CachePolicy> make_gdsf() { return std::make_unique<Gdsf>(); }

}
