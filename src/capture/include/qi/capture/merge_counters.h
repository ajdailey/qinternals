#pragma once

#include <cstddef>
#include <cstdint>

namespace qi::capture {

// What the merge did with the records, since the capture started.
struct MergeCounters {
  std::uint64_t records = 0;        // Taken from both channels.
  std::uint64_t late = 0;           // Arrived past the reorder window: placed after later rows.
  std::uint64_t early = 0;          // Stored before their window passed: the window was full.
  std::uint64_t unpaired = 0;       // Operations stored without their completion.
  std::uint64_t lone_ends = 0;      // Completions without an operation in the window.
  std::uint64_t lone_paths = 0;     // Rename, link and delete paths without their operation.
  std::uint64_t half_stacks = 0;    // Rows whose stack lacks its user part.
  std::uint64_t lone_stacks = 0;    // User parts without their operation in the window.
  std::uint64_t names_evicted = 0;  // Names dropped at a table's bound.
  std::uint64_t processes_evicted = 0;
  std::uint64_t modules_refused = 0;
  std::uint64_t filter_threads_evicted = 0;  // Filter passes dropped at their bound.
  std::size_t held = 0;                      // Records in the window now, and at most.
  std::size_t peak_held = 0;
  std::size_t held_bytes = 0;  // Their parts and joined texts now.
};

// The capture's memory outside its store, each part with a bound ("Bounds" in
// src/capture/docs/bounds.md).
struct MergeBytes {
  std::size_t window = 0;     // The records held, with their parts.
  std::size_t names = 0;      // Files and registry keys, and the renames.
  std::size_t processes = 0;  // With their modules.
  std::size_t filter_passes = 0;
  // Both queues, allocated at the start, and the start's snapshot: freed when the merge ends.
  std::size_t channels = 0;
  std::size_t open_objects = 0;

  [[nodiscard]] std::size_t Total() const noexcept {
    return window + names + processes + filter_passes + channels + open_objects;
  }
};

}  // namespace qi::capture
