// metrics: Prometheus exposition with duration observations in microseconds
#include "vesta/metrics/metrics.h"

#include <algorithm>
#include <limits>
#include <locale>
#include <sstream>
#include <string_view>

namespace vesta::metrics {
namespace {

constexpr size_t kFiniteBuckets = 25;
constexpr auto kBounds = [] {
  std::array<uint64_t, kFiniteBuckets> bounds{};
  for (size_t index = 0; index + 1 < bounds.size(); ++index) {
    bounds[index] = uint64_t{1} << index;
  }
  bounds.back() = 10'000'000;
  return bounds;
}();
static_assert(kFiniteBuckets < kHistogramBuckets);
static_assert(std::atomic<uint64_t>::is_always_lock_free);
static_assert(std::atomic<int64_t>::is_always_lock_free);

void duration_seconds(std::ostream& out, uint64_t microseconds) {
  constexpr uint64_t scale = 1'000'000;
  out << microseconds / scale;
  if (microseconds % scale != 0) {
    auto fraction = std::to_string(scale + microseconds % scale).substr(1);
    fraction.resize(fraction.find_last_not_of('0') + 1);
    out << '.' << fraction;
  }
}

template <class Metric>
void render_values(std::ostream& out, const std::map<std::string, Metric>& metrics,
                   std::string_view type) {
  std::string_view last_family;
  for (const auto& [series, metric] : metrics) {
    const auto family = std::string_view(series).substr(0, series.find('{'));
    if (family != last_family) {
      out << "# TYPE " << family << ' ' << type << '\n';
      last_family = family;
    }
    out << series << ' ' << metric.value() << '\n';
  }
}

}

struct Registry::Impl {
  std::map<std::string, Counter> counters;
  std::map<std::string, Gauge> gauges;
  std::map<std::string, Histogram> histograms;
  mutable std::mutex mutex;
};

void Histogram::observe(uint64_t value) {
  const auto bucket = std::lower_bound(kBounds.begin(), kBounds.end(), value);
  buckets_[bucket - kBounds.begin()].fetch_add(1, std::memory_order_relaxed);
  sum_.fetch_add(value, std::memory_order_relaxed);
  count_.fetch_add(1, std::memory_order_relaxed);
}

Registry::Registry() : impl_(std::make_unique<Impl>()) {
  impl_->histograms.try_emplace("vesta_commit_latency_seconds");
  impl_->histograms.try_emplace("vesta_fsync_batch_records");
  impl_->histograms.try_emplace("vesta_recovery_seconds");
  impl_->histograms.try_emplace("vesta_resume_stall_seconds");
  impl_->gauges.try_emplace("vesta_queue_depth");
  impl_->gauges.try_emplace("vesta_queue_bytes");
  impl_->gauges.try_emplace("vesta_write_path_open");
  impl_->counters.try_emplace("vesta_prefetch_wasted_bytes_total");
}

Registry::~Registry() = default;

Counter& Registry::counter(const std::string& name) {
  const std::lock_guard lock(impl_->mutex);
  return impl_->counters[name];
}

Gauge& Registry::gauge(const std::string& name) {
  const std::lock_guard lock(impl_->mutex);
  return impl_->gauges[name];
}

Histogram& Registry::histogram(const std::string& name) {
  const std::lock_guard lock(impl_->mutex);
  return impl_->histograms[name];
}

std::string Registry::render_prometheus() const {
  const std::lock_guard lock(impl_->mutex);
  std::ostringstream out;
  out.imbue(std::locale::classic());
  render_values(out, impl_->counters, "counter");
  render_values(out, impl_->gauges, "gauge");

  for (const auto& [name, histogram] : impl_->histograms) {
    const bool in_seconds = name.ends_with("_seconds");
    out << "# TYPE " << name << " histogram\n";
    uint64_t cumulative = 0;
    for (size_t index = 0; index < kBounds.size(); ++index) {
      cumulative += histogram.bucket(index);
      out << name << "_bucket{le=\"";
      if (in_seconds) {
        duration_seconds(out, kBounds[index]);
      } else {
        out << kBounds[index];
      }
      out << "\"} " << cumulative << '\n';
    }
    cumulative += histogram.bucket(kBounds.size());
    out << name << "_bucket{le=\"+Inf\"} " << cumulative << '\n';
    out << name << "_sum ";
    if (in_seconds) {
      duration_seconds(out, histogram.sum());
    } else {
      out << histogram.sum();
    }
    out << '\n' << name << "_count " << cumulative << '\n';
  }
  return out.str();
}

}
