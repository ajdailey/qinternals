#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "event_rates.h"
#include "qi/native/performance_clock.h"

namespace qi::services::detail {

// Keys a KeyedCounters keeps at most; past it, Publish drops those counted least recently.
inline constexpr std::size_t kMaxCounterKeys = std::size_t{1} << 16U;

// Where a `Counts` holds its byte totals and rates.
template <typename Counts>
struct FlowFields {
  std::uint64_t Counts::* out;
  std::uint64_t Counts::* in;
  std::uint64_t Counts::* out_rate;
  std::uint64_t Counts::* in_rate;
  // The FILETIME of the rates' earliest byte; null for a `Counts` without it.
  std::uint64_t Counts::* rated_from = nullptr;
};

// The bytes of one session's events per `Key`: totals over every event, rates by event time
// (EventRate). `Counts` is what is published for a key. Not thread-safe: the owning counters hold
// their lock across each call.
template <typename Key, typename Counts>
class KeyedCounters {
 public:
  explicit KeyedCounters(const FlowFields<Counts>& fields) : fields_(fields) {}

  // Adds one event with its time stamp. The returned counts are `key`'s, for what `Counts` holds
  // beside bytes; they stay valid until the next Publish.
  Counts& Add(const Key& key, const RateInterval& interval, std::int64_t timestamp,
              const ByteFlow& bytes) {
    Entry& entry = entries_[key];
    entry.last_added = ++added_;
    entry.counts.*fields_.out += bytes.out;
    entry.counts.*fields_.in += bytes.in;
    entry.rate.Add(interval, timestamp, bytes);
    return entry.counts;
  }

  // Each key's counts, the rates those of `interval`; `now` places them in system time. Call it
  // after every RateInterval::Advance.
  [[nodiscard]] std::map<Key, Counts> Publish(const RateInterval& interval,
                                              const native::PerformanceClock& now) {
    DropLeastRecent();
    std::map<Key, Counts> published;
    for (auto& [key, entry] : entries_) {
      const FlowRate rate = entry.rate.Over(interval);
      entry.counts.*fields_.out_rate = rate.per_second.out;
      entry.counts.*fields_.in_rate = rate.per_second.in;
      if (fields_.rated_from != nullptr) {
        entry.counts.*fields_.rated_from = rate.from ? SystemTimeAt(now, *rate.from) : 0;
      }
      published.emplace_hint(published.end(), key, entry.counts);
    }
    return published;
  }

 private:
  struct Entry {
    Counts counts;
    EventRate rate;
    std::uint64_t last_added = 0;  // The Add sequence of its latest event.
  };

  void DropLeastRecent() {
    if (entries_.size() <= kMaxCounterKeys) {
      return;
    }
    std::vector<std::uint64_t> sequences;
    sequences.reserve(entries_.size());
    for (const auto& [key, entry] : entries_) {
      sequences.push_back(entry.last_added);
    }
    const auto cut =
        sequences.begin() + static_cast<std::ptrdiff_t>(entries_.size() - kMaxCounterKeys);
    std::nth_element(sequences.begin(), cut, sequences.end());
    const std::uint64_t oldest_kept = *cut;
    std::erase_if(entries_,
                  [oldest_kept](const auto& item) { return item.second.last_added < oldest_kept; });
  }

  FlowFields<Counts> fields_;
  std::map<Key, Entry> entries_;
  std::uint64_t added_ = 0;
};

}  // namespace qi::services::detail
