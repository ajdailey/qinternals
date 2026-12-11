#pragma once

#include <cstdint>

#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {

// How far each shaded cell of a row is up its scale, 0 to 1. 0 is unshaded: a value of 0, unknown
// or failed.
struct HeatFractions {
  float cpu = 0;            // Of every processor; 0 on Idle's row, whose time is not load.
  float private_bytes = 0;  // Of physical memory.
  float working_set = 0;    // Of physical memory.
  float io = 0;             // Of the largest rate shown.

  friend bool operator==(const HeatFractions&, const HeatFractions&) = default;
};

// The top of each scale; 0 leaves its cells unshaded. CPU's is 100.
struct HeatScale {
  std::uint64_t physical_bytes = 0;
  std::uint64_t io_bytes_per_second = 0;
};

[[nodiscard]] HeatFractions Heat(const ProcessRow& row, const HeatScale& scale);

}  // namespace qi::snapshot
