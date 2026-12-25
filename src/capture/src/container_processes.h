#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

#include "process_tracker.h"
#include "reorder_window.h"

namespace qi::capture::detail {

// The processes that run in a Windows container, as far as the registry shows it: an open or a
// create below another key that Windows sends to the host's registry (STATUS_REPARSE_GLOBAL) marks
// its process, and so every process that one started. In a container a key opened by name is the
// container's copy, under \REGISTRY\WC, so the name asked for is not the key's. Not thread-safe.
class ContainerProcesses {
 public:
  // Every record as it arrives: the mark counts at once for the rows still held.
  void Arrived(const HeldRecord& held);
  // Every open and create as it leaves the window, with its process.
  void Taken(const HeldRecord& held, ProcessInstance& process);

  // Whether the process with this id, or one it descends from, is marked. Once one is, true also
  // for an evicted id. While a mark waits in the window it counts for every instance of its PID.
  [[nodiscard]] bool Has(const ProcessTracker& processes, std::uint32_t id) const;
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  bool any_ = false;  // Whether a mark ever came.
  // Records held that mark their process, by PID.
  std::unordered_map<std::uint32_t, std::uint32_t> waiting_;
};

}  // namespace qi::capture::detail
