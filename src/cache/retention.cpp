// retention: lifecycle-weighted GDSF with an expiring, capped waiting bonus
// SPEC: spec.md#cache-policies
#include <algorithm>
#include <map>
#include <set>

#include "vesta/cache/cache.h"

namespace vesta::cache {
namespace {

constexpr unsigned kMaxFrequency = 256;

class Retention final : public CachePolicy {
  using Scores = std::set<std::pair<double, Key>>;
  using Lifecycle = session::Lifecycle;

  struct Entry {
    unsigned frequency;
    uint64_t charged;
    double cost;
    double base;
    Scores::iterator score;
  };

  struct Session {
    Lifecycle lifecycle = Lifecycle::kIdle;
    std::optional<int64_t> expires_at;
    uint64_t admitted = 0;
    bool bonus = false;
    bool seen = false;
    uint64_t max_version = 0;
    std::optional<uint64_t> hinted_version;
    std::set<Key> keys;
  };

  struct Tenant {
    double clock = 0.0;
    Scores scores;
    std::map<Key, Entry> entries;
    std::map<std::string, Session> sessions;
    std::set<std::string> waiting;
    uint64_t resident = 0;
    uint64_t peak = 0;
    uint64_t next_admit = 0;
    bool dirty = false;
  };

 public:
  Retention(RetentionParams params, double waiting_scale)
      : params_(params), waiting_scale_(waiting_scale) {}

  void on_insert(const Key& key, uint64_t charged, double cost) override {
    auto& tenant = tenants_[key.tenant];
    auto& session = tenant.sessions[key.session];
    if (tenant.entries.contains(key)) return;
    const bool advanced = !session.seen || key.version > session.max_version;
    if (advanced) {
      session.seen = true;
      session.max_version = key.version;
    }
    Entry entry{1, std::max(uint64_t{1}, charged), cost, tenant.clock, {}};
    const auto [found, inserted] = tenant.entries.try_emplace(key, entry);
    try {
      found->second.score =
          tenant.scores.emplace(priority(session, key.version, found->second), key).first;
    } catch (...) {
      tenant.entries.erase(found);
      throw;
    }
    session.keys.insert(key);
    tenant.resident += found->second.charged;
    tenant.peak = std::max(tenant.peak, tenant.resident);
    tenant.dirty = true;
    if (advanced) rescore(tenant, session);
  }

  void on_hit(const Key& key) override {
    auto tenant = tenants_.find(key.tenant);
    if (tenant == tenants_.end()) return;
    auto& state = tenant->second;
    auto found = state.entries.find(key);
    if (found == state.entries.end()) return;
    auto& entry = found->second;
    entry.frequency = std::min(entry.frequency + 1, kMaxFrequency);
    entry.base = state.clock;
    reposition(state, key, entry, state.sessions[key.session]);
  }

  void on_hint(const std::string& tenant, const std::string& session, Hint hint,
               int64_t now) override {
    auto& state = tenants_[tenant];
    if (hint.version && hint.lifecycle == Lifecycle::kIdle && !state.sessions.contains(session)) {
      return;
    }
    auto& entry = state.sessions[session];
    if (hint.version && entry.hinted_version && *hint.version <= *entry.hinted_version) return;
    entry.hinted_version = hint.version;
    const bool was_waiting = entry.lifecycle == Lifecycle::kWaitingTool;
    entry.lifecycle = hint.lifecycle;
    if (hint.lifecycle == Lifecycle::kWaitingTool) {
      entry.expires_at = hint.resume_at_ms ? *hint.resume_at_ms : now + params_.hint_ttl_ms;
      if (!was_waiting) entry.admitted = state.next_admit++;
      state.waiting.insert(session);
    } else {
      entry.expires_at.reset();
      entry.bonus = false;
      state.waiting.erase(session);
    }
    state.dirty = true;
    refresh(state, now);
    rescore(state, entry);
  }

  std::optional<Key> victim(const std::string& tenant, int64_t now) override {
    auto found = tenants_.find(tenant);
    if (found == tenants_.end()) return std::nullopt;
    refresh(found->second, now);
    if (found->second.scores.empty()) return std::nullopt;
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
    state.resident -= found->second.charged;
    state.entries.erase(found);
    state.dirty = true;
    auto session = state.sessions.find(key.session);
    if (session == state.sessions.end()) return;
    session->second.keys.erase(key);
    if (session->second.keys.empty() && session->second.lifecycle == Lifecycle::kIdle) {
      state.sessions.erase(session);
    }
  }

 private:
  double factor(const Session& session, uint64_t version) const {
    if (session.hinted_version ? version != *session.hinted_version
                               : session.seen && version < session.max_version) {
      return 1.0;
    }
    switch (session.lifecycle) {
      case Lifecycle::kRunning:
        return params_.mult_running;
      case Lifecycle::kWaitingTool:
        return session.bonus ? params_.mult_waiting * waiting_scale_ : params_.mult_idle;
      case Lifecycle::kComplete:
        return params_.mult_complete;
      case Lifecycle::kIdle:
        break;
    }
    return params_.mult_idle;
  }

  double priority(const Session& session, uint64_t version, const Entry& entry) const {
    return entry.base +
           entry.frequency * factor(session, version) * entry.cost /
               static_cast<double>(entry.charged);
  }

  void reposition(Tenant& tenant, const Key& key, Entry& entry, const Session& session) {
    const double next = priority(session, key.version, entry);
    if (next == entry.score->first) return;
    auto node = tenant.scores.extract(entry.score);
    node.value().first = next;
    entry.score = tenant.scores.insert(std::move(node)).position;
  }

  void rescore(Tenant& tenant, Session& session) {
    for (const auto& key : session.keys) {
      auto found = tenant.entries.find(key);
      if (found != tenant.entries.end()) reposition(tenant, key, found->second, session);
    }
  }

  uint64_t latest_bytes(const Tenant& tenant, const Session& session) const {
    uint64_t bytes = 0;
    for (const auto& key : session.keys) {
      if (key.version != session.hinted_version.value_or(session.max_version)) continue;
      const auto found = tenant.entries.find(key);
      if (found != tenant.entries.end()) bytes += found->second.charged;
    }
    return bytes;
  }

  void refresh(Tenant& tenant, int64_t now) {
    std::set<std::string> changed;
    for (auto it = tenant.waiting.begin(); it != tenant.waiting.end();) {
      auto& session = tenant.sessions[*it];
      if (session.expires_at && now >= *session.expires_at) {
        session.lifecycle = Lifecycle::kIdle;
        session.expires_at.reset();
        session.bonus = false;
        changed.insert(*it);
        it = tenant.waiting.erase(it);
        tenant.dirty = true;
      } else {
        ++it;
      }
    }
    if (tenant.dirty) {
      std::vector<std::pair<uint64_t, std::string>> order;
      for (const auto& name : tenant.waiting) {
        order.emplace_back(tenant.sessions[name].admitted, name);
      }
      std::sort(order.begin(), order.end());
      const double budget = params_.bonus_cap_frac * static_cast<double>(tenant.peak);
      double used = 0.0;
      for (const auto& [admitted, name] : order) {
        auto& session = tenant.sessions[name];
        const double bytes = static_cast<double>(latest_bytes(tenant, session));
        const bool grant = used + bytes <= budget;
        if (grant) used += bytes;
        if (grant != session.bonus) {
          session.bonus = grant;
          changed.insert(name);
        }
      }
      tenant.dirty = false;
    }
    for (const auto& name : changed) {
      const auto found = tenant.sessions.find(name);
      if (found != tenant.sessions.end()) rescore(tenant, found->second);
    }
  }

  RetentionParams params_;
  double waiting_scale_;
  std::map<std::string, Tenant> tenants_;
};

}

std::unique_ptr<CachePolicy> make_retention(RetentionParams params) {
  return std::make_unique<Retention>(params, 1.0);
}

std::unique_ptr<CachePolicy> make_prefetch(RetentionParams params) {
  return std::make_unique<Retention>(params, 0.5);
}

}
