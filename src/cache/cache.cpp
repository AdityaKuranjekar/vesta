// cache: stub until T130
#include "vesta/cache/cache.h"

namespace vesta::cache {

struct Cache::Impl {};
struct Prefetcher::Impl {};

std::unique_ptr<CachePolicy> make_lru() { unimplemented("make_lru"); }
std::unique_ptr<CachePolicy> make_gdsf() { unimplemented("make_gdsf"); }
std::unique_ptr<CachePolicy> make_arc(uint64_t) { unimplemented("make_arc"); }
std::unique_ptr<CachePolicy> make_retention(RetentionParams) { unimplemented("make_retention"); }
std::unique_ptr<CachePolicy> make_prefetch(RetentionParams) { unimplemented("make_prefetch"); }

Cache::Cache(CacheConfig, PolicyFactory, Loader, CostModel, Clock&)
    : impl_(std::make_unique<Impl>()) {
  unimplemented("Cache");
}
Cache::~Cache() = default;
Result<std::shared_ptr<const std::string>> Cache::get(const Key&) { unimplemented("Cache::get"); }
void Cache::hint(const std::string&, const std::string&, Hint) { unimplemented("Cache::hint"); }
CacheStats Cache::stats(const std::string&) const { unimplemented("Cache::stats"); }

Prefetcher::Prefetcher(Cache&, Clock&) : impl_(std::make_unique<Impl>()) {
  unimplemented("Prefetcher");
}
Prefetcher::~Prefetcher() = default;
void Prefetcher::schedule(const Key&, int64_t) { unimplemented("Prefetcher::schedule"); }
void Prefetcher::cancel(const std::string&, const std::string&) {
  unimplemented("Prefetcher::cancel");
}
void Prefetcher::stop() { unimplemented("Prefetcher::stop"); }

}  // namespace vesta::cache
