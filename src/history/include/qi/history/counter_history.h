#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/history/published.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/system_snapshot.h"

namespace qi::history {

// One hour at the 1 s update interval (System Information keeps that much).
inline constexpr std::size_t kDefaultCapacity = 3600;
// Each tracked process holds a full ring: 1,024 rings of 3,600 20-byte samples is 74 MB.
inline constexpr std::size_t kDefaultMaxProcesses = 1024;
// A ring's first storage, in samples.
inline constexpr std::size_t kFirstSamples = 16;

struct HistoryConfig {
  std::size_t capacity = kDefaultCapacity;  // Samples per ring; the oldest is dropped.
  std::size_t max_processes = kDefaultMaxProcesses;
};

// Counter rings for the system and for each process, read by the toolbar graphs, tray icons,
// Performance Graph and System Information. Append runs one call at a time (the ambient task);
// readers call System and Process from any thread. A process ring is freed once its process has
// been absent for a full ring, or evicted, longest absent first, when a new process would pass
// max_processes; with every tracked process still running, the new process gets no ring
// (untracked counts it).
//
// mutex_ guards the maps and rings. Append allocates new rings and frees old ones outside it and
// holds it only to splice map nodes and write one sample per ring; a reader holds it while it
// copies a slice.
class CounterHistory {
 public:
  explicit CounterHistory(HistoryConfig config = {});

  void Append(const snapshot::ProcessSnapshot& processes, const snapshot::SystemSnapshot& system);

  [[nodiscard]] std::shared_ptr<const SystemSlice> System() const;
  // Null when `key` has no ring.
  [[nodiscard]] std::shared_ptr<const ProcessSlice> Process(const ProcessKey& key) const;
  [[nodiscard]] std::size_t tracked() const;
  [[nodiscard]] std::uint64_t untracked() const;

 private:
  // Storage starts at kFirstSamples and doubles up to capacity; Append grows it before a push
  // into a full one.
  template <typename Sample>
  struct Ring {
    explicit Ring(std::size_t ring_capacity)
        : storage(std::min(ring_capacity, kFirstSamples)), capacity(ring_capacity) {}
    void Push(const Sample& sample);
    [[nodiscard]] std::vector<Sample> Ordered() const;
    [[nodiscard]] bool NeedsGrowth() const noexcept {
      return count == storage.size() && storage.size() < capacity;
    }
    // The samples in order in storage of the next size; Append adopts it under the lock.
    [[nodiscard]] std::vector<Sample> Grown() const;
    // Takes `grown` as storage and leaves the old storage in it, to be freed after the lock.
    void Adopt(std::vector<Sample>& grown) noexcept;

    std::vector<Sample> storage;
    std::size_t capacity;
    std::size_t next = 0;
    std::size_t count = 0;
  };
  struct ProcessRing {
    explicit ProcessRing(std::size_t capacity) : ring(capacity) {}
    Ring<ProcessSample> ring;
    std::uint64_t last_seen = 0;
  };

  HistoryConfig config_;
  mutable std::mutex mutex_;  // Guards the members below; Append is their only writer.
  std::uint64_t tick_ = 0;
  Ring<SystemSample> system_;
  std::vector<Ring<CpuSample>> processors_;
  std::map<ProcessKey, ProcessRing> processes_;
  std::uint64_t untracked_ = 0;
};

}  // namespace qi::history
