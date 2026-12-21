// cache: tenant quotas and policy-driven admission
#include "vesta/cache/cache.h"

#include <algorithm>
#include <limits>
#include <memory_resource>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace vesta::cache {

namespace detail {
std::size_t allocation_charge(std::size_t bytes, std::size_t alignment);
std::unique_ptr<std::pmr::memory_resource> make_arena(uint64_t quota);
uint64_t occupied(const std::pmr::memory_resource& arena);
bool set_prefetch_fill(bool active);
}

namespace {

thread_local bool prefetch_fill_active = false;

struct EntryKey {
  std::string_view session;
  uint64_t version;
  std::array<std::byte, 32> digest;
  auto operator<=>(const EntryKey&) const = default;
};

EntryKey entry_key(const Key& key) {
  return {key.session, key.version, key.digest};
}

using Entries = std::pmr::map<EntryKey, std::pmr::vector<char>>;

uint64_t entry_node_charge() {
  auto arena = detail::make_arena(std::numeric_limits<uint64_t>::max());
  Entries entries(arena.get());
  entries.try_emplace(EntryKey{});
  return detail::occupied(*arena);
}

struct Tenant {
  Tenant(uint64_t quota, std::unique_ptr<CachePolicy> eviction_policy)
      : arena(detail::make_arena(quota)), entries(arena.get()),
        policy(std::move(eviction_policy)) {
    if (!policy) {
      throw std::invalid_argument("cache policy factory returned null");
    }
    stats.reserved = quota;
  }

  std::unique_ptr<std::pmr::memory_resource> arena;
  Entries entries;
  std::unique_ptr<CachePolicy> policy;
  CacheStats stats;
  std::map<Key, uint64_t> prefetched;
};

}

bool detail::set_prefetch_fill(bool active) {
  return std::exchange(prefetch_fill_active, active);
}

struct Cache::Impl {
  Impl(CacheConfig config, PolicyFactory factory, Loader read, CostModel model, Clock& time)
      : loader(std::move(read)), cost(model), clock(time) {
    if (config.shared_reserve > config.capacity) {
      throw std::invalid_argument("cache shared reserve exceeds capacity");
    }
    auto available = config.capacity - config.shared_reserve;
    for (const auto& entry : config.per_tenant_quota) {
      if (entry.second > available) {
        throw std::invalid_argument("cache tenant quotas exceed available capacity");
      }
      available -= entry.second;
    }
    for (const auto& [name, quota] : config.per_tenant_quota) {
      tenants.try_emplace(name, quota, factory());
    }
  }

  std::mutex mutex;
  std::map<std::string, Tenant> tenants;
  Loader loader;
  CostModel cost;
  Clock& clock;
  const uint64_t node_charge = entry_node_charge();
};


Cache::Cache(CacheConfig config, PolicyFactory policy, Loader loader, CostModel cost, Clock& clock)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(policy),
                                   std::move(loader), cost, clock)) {}

Cache::~Cache() = default;

Result<std::shared_ptr<const std::string>> Cache::get(const Key& key) {
  return get(key, impl_->loader);
}

Result<std::shared_ptr<const std::string>> Cache::get(const Key& key, const Loader& loader) {
  const auto lookup = entry_key(key);
  const bool filling = prefetch_fill_active;
  std::unique_lock lock(impl_->mutex);
  const auto tenant_it = impl_->tenants.find(key.tenant);
  Tenant* tenant = tenant_it == impl_->tenants.end() ? nullptr : &tenant_it->second;
  if (tenant) {
    if (auto found = tenant->entries.find(lookup); found != tenant->entries.end()) {
      if (!filling) {
        ++tenant->stats.hits;
        tenant->policy->on_hit(key);
        tenant->prefetched.erase(key);
      }
      const auto& bytes = found->second;
      return std::make_shared<const std::string>(bytes.data() + lookup.session.size(),
                                                 bytes.size() - lookup.session.size() - 1);
    }
    if (!filling) ++tenant->stats.misses;
  }

  lock.unlock();
  if (!loader) return make_error(Code::kUnavailable);
  auto loaded = loader(key);
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  auto result = std::make_shared<const std::string>(std::move(*loaded));
  if (!tenant || lookup.session.size() >= std::numeric_limits<std::size_t>::max() - result->size()) {
    return result;
  }

  const auto bytes = lookup.session.size() + result->size() + 1;
  const auto quota = tenant->stats.reserved;
  const auto overhead = detail::allocation_charge(0, alignof(char));
  if (bytes > quota || impl_->node_charge > quota - bytes ||
      overhead > quota - bytes - impl_->node_charge) {
    return result;
  }
  const auto charge = impl_->node_charge + detail::allocation_charge(bytes, alignof(char));

  lock.lock();
  if (tenant->entries.contains(lookup)) {
    return result;
  }
  while (charge > quota - detail::occupied(*tenant->arena)) {
    auto victim = tenant->policy->victim(key.tenant, impl_->clock.now_ms());
    if (!victim || victim->tenant != key.tenant) {
      return result;
    }
    const auto found = tenant->entries.find(entry_key(*victim));
    if (found == tenant->entries.end()) {
      return result;
    }
    tenant->policy->on_erase(*victim);
    if (const auto unused = tenant->prefetched.find(*victim); unused != tenant->prefetched.end()) {
      tenant->stats.wasted_prefetch += unused->second;
      tenant->prefetched.erase(unused);
    }
    tenant->entries.erase(found);
    ++tenant->stats.evictions;
  }

  std::pmr::vector<char> storage(bytes, tenant->arena.get());
  auto payload = std::copy(lookup.session.begin(), lookup.session.end(), storage.begin());
  std::copy(result->begin(), result->end(), payload);
  const EntryKey stored_key{{storage.data(), lookup.session.size()}, key.version, key.digest};
  auto inserted = tenant->entries.try_emplace(stored_key, std::move(storage)).first;
  try {
    tenant->policy->on_insert(key, charge, impl_->cost.cost(result->size()));
  } catch (...) {
    tenant->entries.erase(inserted);
    throw;
  }
  if (filling) tenant->prefetched.emplace(key, result->size());
  return result;
}

void Cache::hint(const std::string& tenant, const std::string& session, Hint hint) {
  std::lock_guard lock(impl_->mutex);
  if (auto found = impl_->tenants.find(tenant); found != impl_->tenants.end()) {
    found->second.policy->on_hint(tenant, session, hint, impl_->clock.now_ms());
  }
}

CacheStats Cache::stats(const std::string& tenant) const {
  std::lock_guard lock(impl_->mutex);
  const auto found = impl_->tenants.find(tenant);
  if (found == impl_->tenants.end()) {
    return {};
  }
  auto stats = found->second.stats;
  stats.occupied = detail::occupied(*found->second.arena);
  return stats;
}

}
