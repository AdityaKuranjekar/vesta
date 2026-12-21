// prefetch: single low-priority worker that fills the cache at scheduled times
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

#include "vesta/cache/cache.h"

#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#endif

namespace vesta::cache {

namespace detail {
bool set_prefetch_fill(bool active);
}

namespace {

using JobId = std::pair<std::string, std::string>;

struct FillScope {
  FillScope() : previous(detail::set_prefetch_fill(true)) {}
  ~FillScope() { detail::set_prefetch_fill(previous); }
  FillScope(const FillScope&) = delete;
  FillScope& operator=(const FillScope&) = delete;
  bool previous;
};

}

struct Prefetcher::Impl {
  Impl(Cache& target, Clock& time) : cache(target), clock(time) {
    worker = std::thread([this] { run(); });
  }

  void run() {
#ifdef __linux__
    sched_param param{};
    pthread_setschedparam(pthread_self(), SCHED_IDLE, &param);
#endif
    std::unique_lock lock(mutex);
    while (!stopping) {
      if (jobs.empty()) {
        wake.wait(lock, [this] { return stopping || !jobs.empty(); });
        continue;
      }
      const auto now = clock.now_ms();
      auto due = jobs.end();
      for (auto it = jobs.begin(); it != jobs.end(); ++it) {
        if (it->second.first <= now && (due == jobs.end() || it->second.first < due->second.first)) {
          due = it;
        }
      }
      if (due == jobs.end()) {
        wake.wait_for(lock, std::chrono::milliseconds(1));
        continue;
      }
      const Key key = due->second.second;
      in_flight = due->first;
      jobs.erase(due);
      lock.unlock();
      {
        FillScope scope;
        (void)cache.get(key);
      }
      lock.lock();
      in_flight.reset();
      settled.notify_all();
    }
  }

  Cache& cache;
  Clock& clock;
  std::mutex mutex;
  std::condition_variable wake;
  std::condition_variable settled;
  std::map<JobId, std::pair<int64_t, Key>> jobs;
  std::optional<JobId> in_flight;
  bool stopping = false;
  std::thread worker;
};

Prefetcher::Prefetcher(Cache& cache, Clock& clock) : impl_(std::make_unique<Impl>(cache, clock)) {}

Prefetcher::~Prefetcher() { stop(); }

void Prefetcher::schedule(const Key& key, int64_t at_ms) {
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->stopping) return;
    impl_->jobs.insert_or_assign(JobId{key.tenant, key.session}, std::pair{at_ms, key});
  }
  impl_->wake.notify_all();
}

void Prefetcher::cancel(const std::string& tenant, const std::string& session) {
  std::unique_lock lock(impl_->mutex);
  const JobId id{tenant, session};
  impl_->jobs.erase(id);
  impl_->settled.wait(lock, [&] { return impl_->in_flight != id; });
}

void Prefetcher::stop() {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->stopping = true;
    impl_->jobs.clear();
  }
  impl_->wake.notify_all();
  if (impl_->worker.joinable() && impl_->worker.get_id() != std::this_thread::get_id()) {
    impl_->worker.join();
  }
}

}
