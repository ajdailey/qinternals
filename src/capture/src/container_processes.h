#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

#include "process_tracker.h"

namespace qi::capture::detail {

// The processes that run in a Windows container, as far as the registry shows it: one that opened a
// key by the host's name for it and got a key under \REGISTRY\WC, the container's copy (KeyBlocks
// finds both), and every process it started. No name such a process asked for tells its key. Not
// thread-safe.
class ContainerProcesses {
 public:
  // An operation in the window shows that `pid` is one: it counts at once for the rows still held,
  void Expect(std::uint32_t pid);
  // until the operation leaves the window.
  void Passed(std::uint32_t pid);
  // The process with ProcessInfo::id `id` is one.
  void Mark(ProcessTracker& processes, std::uint32_t id);

  // Whether the process with this id, or one it descends from, is marked. Once one is, true also
  // for an evicted id. An expected mark counts for every instance of its PID.
  [[nodiscard]] bool Has(const ProcessTracker& processes, std::uint32_t id) const;
  // The processes Mark marked.
  [[nodiscard]] std::size_t marked() const noexcept { return marked_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  bool any_ = false;  // Whether a mark ever came.
  std::size_t marked_ = 0;
  // Expect's calls not Passed, by PID.
  std::unordered_map<std::uint32_t, std::uint32_t> waiting_;
};

}  // namespace qi::capture::detail
