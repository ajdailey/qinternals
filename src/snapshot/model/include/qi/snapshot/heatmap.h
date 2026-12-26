#pragma once

#include <cstdint>
#include <optional>

#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {

// How far each shaded cell of a row is up its scale, 0 to 1. 0 is unshaded: a value of 0, unknown
// or failed.
struct HeatFractions {
  float cpu = 0;             // Of every processor; 0 on Idle's row, whose time is not load.
  float private_bytes = 0;   // Of physical memory.
  float working_set = 0;     // Of physical memory.
  float io = 0;              // Of the largest rate shown.
  float memory_percent = 0;  // Private working set of physical memory.
  float network = 0;         // Of the largest network rate shown.
  float disk = 0;            // Of the largest disk rate shown.

  friend bool operator==(const HeatFractions&, const HeatFractions&) = default;
};

// The top of each scale; 0 leaves its cells unshaded. CPU's is 100.
struct HeatScale {
  std::uint64_t physical_bytes = 0;
  std::uint64_t io_bytes_per_second = 0;
  std::uint64_t network_bytes_per_second = 0;
  std::uint64_t disk_bytes_per_second = 0;
};

// A row's rates from the counters sessions (ProcessActivity::RateOf); nullopt when uncounted.
struct CountedRates {
  std::optional<std::uint64_t> network{};  // Send plus receive.
  std::optional<std::uint64_t> disk{};     // Read plus write.
};

[[nodiscard]] HeatFractions Heat(const ProcessRow& row, const HeatScale& scale,
                                 const CountedRates& rates);

}  // namespace qi::snapshot
