// metrics: stub until T120
#include "vesta/metrics/metrics.h"

#include "vesta/common/status.h"

namespace vesta::metrics {

struct Registry::Impl {};

void Histogram::observe(uint64_t) { unimplemented("Histogram::observe"); }
Registry::Registry() : impl_(std::make_unique<Impl>()) {}
Registry::~Registry() = default;
Counter& Registry::counter(const std::string&) { unimplemented("Registry::counter"); }
Gauge& Registry::gauge(const std::string&) { unimplemented("Registry::gauge"); }
Histogram& Registry::histogram(const std::string&) { unimplemented("Registry::histogram"); }
std::string Registry::render_prometheus() const { unimplemented("Registry::render_prometheus"); }

}  // namespace vesta::metrics
