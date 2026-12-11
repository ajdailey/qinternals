#include "qi/history/counter_history.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace qi::history {
namespace {

constexpr std::uint64_t kKib = 1024;

[[nodiscard]] std::uint32_t Kib(std::uint64_t bytes) noexcept {
  return static_cast<std::uint32_t>(
      std::min<std::uint64_t>(bytes / kKib, std::numeric_limits<std::uint32_t>::max()));
}

[[nodiscard]] ProcessSample SampleOf(const snapshot::ProcessRow& row) noexcept {
  return ProcessSample{
      .cpu_percent = static_cast<float>(row.cpu_percent.value_or(0)),
      .io_kib_per_second = Kib(row.io_bytes_per_second.value_or(0)),
      .private_kib = Kib(row.private_bytes.value_or(0)),
      .working_set_kib = Kib(row.working_set.value_or(0)),
      .deltas_known = row.cpu_percent.has_value() && row.io_bytes_per_second.has_value(),
      .memory_known = row.private_bytes.has_value() && row.working_set.has_value()};
}

[[nodiscard]] SystemSample SampleOf(const snapshot::SystemSnapshot& system) {
  SystemSample sample{.time = std::chrono::system_clock::now(),
                      .cpu = system.cpu,
                      .commit_bytes = std::nullopt,
                      .physical_used_bytes = std::nullopt,
                      .io = system.io_rates};
  if (system.memory) {
    sample.commit_bytes = system.memory->commit_total;
    sample.physical_used_bytes = system.memory->physical_total - system.memory->physical_available;
  }
  return sample;
}

}  // namespace

template <typename Sample>
void CounterHistory::Ring<Sample>::Push(const Sample& sample) {
  storage.at(next) = sample;
  next = (next + 1) % storage.size();
  count = std::min(count + 1, storage.size());
}

template <typename Sample>
std::vector<Sample> CounterHistory::Ring<Sample>::Grown() const {
  std::vector<Sample> grown = Ordered();
  grown.resize(std::min(capacity, std::max(kFirstSamples, 2 * storage.size())));
  return grown;
}

template <typename Sample>
void CounterHistory::Ring<Sample>::Adopt(std::vector<Sample>& grown) noexcept {
  storage.swap(grown);
  next = count;
}

template <typename Sample>
std::vector<Sample> CounterHistory::Ring<Sample>::Ordered() const {
  std::vector<Sample> ordered;
  ordered.reserve(count);
  const std::size_t start = (next + storage.size() - count) % storage.size();
  for (std::size_t i = 0; i < count; ++i) {
    ordered.push_back(storage.at((start + i) % storage.size()));
  }
  return ordered;
}

CounterHistory::CounterHistory(HistoryConfig config)
    : config_{.capacity = std::max<std::size_t>(config.capacity, 1),
              .max_processes = config.max_processes},
      system_(config_.capacity) {}

void CounterHistory::Append(const snapshot::ProcessSnapshot& processes,
                            const snapshot::SystemSnapshot& system) {
  // Decide under the lock with no allocation: the vectors are reserved first, to bounds the maps
  // cannot pass.
  std::vector<ProcessKey> evict;
  evict.reserve(config_.max_processes + processes.rows.size());
  std::vector<ProcessKey> add;
  add.reserve(processes.rows.size());
  std::uint64_t refused = 0;
  std::uint64_t tick = 0;
  std::size_t processor_count = 0;
  {
    const std::scoped_lock lock(mutex_);
    tick = tick_ + 1;
    processor_count = processors_.size();
    for (const auto& [key, ring] : processes_) {
      if (processes.Find(key) == nullptr && tick - ring.last_seen >= config_.capacity) {
        evict.push_back(key);
      }
    }
    std::size_t tracked = processes_.size() - evict.size();
    for (const snapshot::ProcessRow& row : processes.rows) {
      if (processes_.contains(row.key)) {
        continue;
      }
      if (tracked >= config_.max_processes) {
        // Evict the absent ring seen longest ago, if any.
        const ProcessRing* oldest = nullptr;
        ProcessKey oldest_key;
        for (const auto& [key, ring] : processes_) {
          if (processes.Find(key) == nullptr && !std::ranges::contains(evict, key) &&
              (oldest == nullptr || ring.last_seen < oldest->last_seen)) {
            oldest = &ring;
            oldest_key = key;
          }
        }
        if (oldest == nullptr) {
          ++refused;
          continue;
        }
        evict.push_back(oldest_key);
        --tracked;
      }
      add.push_back(row.key);
      ++tracked;
    }
  }

  // Allocate outside the lock.
  std::map<ProcessKey, ProcessRing> fresh;
  for (const ProcessKey& key : add) {
    fresh.try_emplace(key, config_.capacity);
  }
  std::vector<Ring<CpuSample>> new_processors;
  const std::size_t processors =
      system.processor_usage ? system.processor_usage->size() : processor_count;
  if (processors != processor_count) {
    new_processors.reserve(processors);
    for (std::size_t i = 0; i < processors; ++i) {
      new_processors.emplace_back(config_.capacity);
    }
  }
  std::vector<std::map<ProcessKey, ProcessRing>::node_type> released;
  released.reserve(evict.size());
  const SystemSample system_sample = SampleOf(system);
  // Full rings grow before the push. Append is the only writer, so it reads the rings here
  // without the lock; readers only read them.
  std::vector<SystemSample> grown_system;
  if (system_.NeedsGrowth()) {
    grown_system = system_.Grown();
  }
  std::vector<std::pair<Ring<CpuSample>*, std::vector<CpuSample>>> grown_processors;
  if (processors == processor_count) {
    for (Ring<CpuSample>& ring : processors_) {
      if (ring.NeedsGrowth()) {
        grown_processors.emplace_back(&ring, ring.Grown());
      }
    }
  }
  std::vector<std::pair<Ring<ProcessSample>*, std::vector<ProcessSample>>> grown_processes;
  for (const snapshot::ProcessRow& row : processes.rows) {
    const auto ring = processes_.find(row.key);
    if (ring != processes_.end() && ring->second.ring.NeedsGrowth()) {
      grown_processes.emplace_back(&ring->second.ring, ring->second.ring.Grown());
    }
  }

  {
    const std::scoped_lock lock(mutex_);
    for (const ProcessKey& key : evict) {
      released.push_back(processes_.extract(key));
    }
    while (!fresh.empty()) {
      processes_.insert(fresh.extract(fresh.begin()));
    }
    if (processors != processor_count) {
      processors_.swap(new_processors);
    }
    if (!grown_system.empty()) {
      system_.Adopt(grown_system);
    }
    for (auto& [ring, grown] : grown_processors) {
      ring->Adopt(grown);
    }
    for (auto& [ring, grown] : grown_processes) {
      ring->Adopt(grown);
    }
    system_.Push(system_sample);
    for (std::size_t i = 0; i < processors_.size(); ++i) {
      CpuSample sample;
      if (system.processor_usage && i < system.processor_usage->size()) {
        if (const std::optional<snapshot::CpuUsage>& usage = system.processor_usage->at(i)) {
          sample = CpuSample{.total_percent = static_cast<float>(usage->total_percent),
                             .kernel_percent = static_cast<float>(usage->kernel_percent),
                             .known = true};
        }
      }
      processors_.at(i).Push(sample);
    }
    for (const snapshot::ProcessRow& row : processes.rows) {
      const auto ring = processes_.find(row.key);
      if (ring != processes_.end()) {
        ring->second.ring.Push(SampleOf(row));
        ring->second.last_seen = tick;
      }
    }
    untracked_ += refused;
    tick_ = tick;
  }
  // `released`, the replaced processor rings and the outgrown storage are freed here, outside the
  // lock.
}

std::shared_ptr<const SystemSlice> CounterHistory::System() const {
  auto slice = std::make_shared<SystemSlice>();
  const std::scoped_lock lock(mutex_);
  slice->last_tick = tick_;
  slice->samples = system_.Ordered();
  slice->processors.reserve(processors_.size());
  for (const Ring<CpuSample>& ring : processors_) {
    slice->processors.push_back(ring.Ordered());
  }
  return slice;
}

std::shared_ptr<const ProcessSlice> CounterHistory::Process(const ProcessKey& key) const {
  const std::scoped_lock lock(mutex_);
  const auto ring = processes_.find(key);
  if (ring == processes_.end()) {
    return nullptr;
  }
  return std::make_shared<const ProcessSlice>(
      ProcessSlice{.last_tick = ring->second.last_seen, .samples = ring->second.ring.Ordered()});
}

std::size_t CounterHistory::tracked() const {
  const std::scoped_lock lock(mutex_);
  return processes_.size();
}

std::uint64_t CounterHistory::untracked() const {
  const std::scoped_lock lock(mutex_);
  return untracked_;
}

}  // namespace qi::history
