// arc: byte-weighted adaptive replacement policy
#include "vesta/cache/cache.h"

#include <algorithm>
#include <iterator>
#include <list>

namespace vesta::cache {
namespace {

class Arc final : public CachePolicy {
 public:
  explicit Arc(uint64_t capacity) : capacity_(capacity) {}

  void on_insert(const Key& key, uint64_t charged, double) override {
    charged = std::max(uint64_t{1}, charged);
    if (charged > capacity_) {
      return;
    }

    const auto [entry, inserted] = entries_.try_emplace(key);
    from_b2_ = false;
    if (!inserted) {
      Queue* source = entry->second.queue;
      from_b2_ = source == &b2_;
      if (source == &b1_) {
        target_ += adjustment(b1_, b2_, charged, capacity_ - target_);
      } else if (from_b2_) {
        target_ -= adjustment(b2_, b1_, charged, target_);
      }
      move(entry->second, t2_, charged);
    } else {
      try {
        t1_.keys.push_back(&entry->first);
      } catch (...) {
        entries_.erase(entry);
        throw;
      }
      t1_.bytes += charged;
      entry->second = {&t1_, std::prev(t1_.keys.end()), charged};
    }
    incoming_ = &entry->first;
    trim_history();
  }

  void on_hit(const Key& key) override {
    const auto entry = entries_.find(key);
    if (entry == entries_.end() || !resident(entry->second)) {
      return;
    }
    incoming_ = nullptr;
    from_b2_ = false;
    move(entry->second, t2_, entry->second.charged);
  }

  void on_hint(const std::string&, const std::string&, Hint, int64_t) override {}

  std::optional<Key> victim(const std::string& tenant, int64_t) override {
    const bool admitting = t1_.bytes + t2_.bytes > capacity_;
    const Key* recent = oldest(t1_, tenant, admitting);
    const Key* frequent = oldest(t2_, tenant, admitting);
    Bytes recent_bytes = t1_.bytes;
    if (admitting && incoming_ != nullptr) {
      const auto& incoming = entries_.at(*incoming_);
      if (incoming.queue == &t1_) {
        recent_bytes -= incoming.charged;
      }
    }
    if (recent != nullptr &&
        (frequent == nullptr || recent_bytes > target_ ||
         (admitting && from_b2_ && recent_bytes == target_))) {
      return *recent;
    }
    if (frequent != nullptr) {
      return *frequent;
    }
    return std::nullopt;
  }

  void on_erase(const Key& key) override {
    const auto entry = entries_.find(key);
    if (entry == entries_.end()) {
      return;
    }
    auto& value = entry->second;
    const bool was_resident = resident(value);
    Queue& history = value.queue == &t1_ ? b1_ : b2_;
    if (incoming_ == &entry->first) {
      incoming_ = nullptr;
      from_b2_ = false;
    }
    if (was_resident) {
      move(value, history, value.charged);
      trim_history();
    } else {
      detach(value);
      entries_.erase(entry);
    }
  }

 private:
  __extension__ using Bytes = unsigned __int128;
  using Order = std::list<const Key*>;

  struct Queue {
    Order keys;
    Bytes bytes = 0;
  };

  struct Entry {
    Queue* queue = nullptr;
    Order::iterator position;
    uint64_t charged = 0;
  };

  using Directory = std::map<Key, Entry>;

  static uint64_t adjustment(const Queue& same, const Queue& other, uint64_t charged,
                             uint64_t limit) {
    const Bytes ratio = std::max(Bytes{1}, other.bytes / same.bytes);
    return static_cast<uint64_t>(std::min(Bytes{limit}, ratio * charged));
  }

  bool resident(const Entry& entry) const {
    return entry.queue == &t1_ || entry.queue == &t2_;
  }

  const Key* oldest(const Queue& queue, const std::string& tenant, bool admitting) const {
    for (const auto* key : queue.keys) {
      if (key->tenant == tenant && (!admitting || key != incoming_)) {
        return key;
      }
    }
    return nullptr;
  }

  static void move(Entry& entry, Queue& queue, uint64_t charged) {
    entry.queue->bytes -= entry.charged;
    queue.keys.splice(queue.keys.end(), entry.queue->keys, entry.position);
    queue.bytes += charged;
    entry.queue = &queue;
    entry.charged = charged;
  }

  static void detach(const Entry& entry) {
    entry.queue->keys.erase(entry.position);
    entry.queue->bytes -= entry.charged;
  }

  void discard_oldest(Queue& queue) {
    const auto entry = entries_.find(*queue.keys.front());
    detach(entry->second);
    entries_.erase(entry);
  }

  void trim_history() {
    while (!b1_.keys.empty() && t1_.bytes + b1_.bytes > capacity_) {
      discard_oldest(b1_);
    }
    while (b1_.bytes + b2_.bytes > capacity_) {
      discard_oldest(b2_.keys.empty() ? b1_ : b2_);
    }
  }

  const uint64_t capacity_;
  uint64_t target_ = 0;
  Queue t1_;
  Queue t2_;
  Queue b1_;
  Queue b2_;
  Directory entries_;
  const Key* incoming_ = nullptr;
  bool from_b2_ = false;
};

}

std::unique_ptr<CachePolicy> make_arc(uint64_t capacity) {
  return std::make_unique<Arc>(capacity);
}

}
