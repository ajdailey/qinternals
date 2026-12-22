#pragma once

#include <optional>
#include <string>

#include "qi/controllers/processes_controller.h"
#include "qi/snapshot/column_layout.h"

namespace qi::ui {

// The string-table words of the Processes tab's header totals: each column's title, shown alone
// while its total is unknown, and its pattern ({}: the number).
struct HeaderWords {
  std::wstring cpu_title;
  std::wstring cpu;
  std::wstring memory_title;
  std::wstring memory;
  std::wstring disk_title;  // The I/O column carries the disks' total.
  std::wstring disk;
  std::wstring network_title;
  std::wstring network;

  [[nodiscard]] static HeaderWords Load();
};

// The header of `column` with the total of the pair `state` shows: CPU, Memory % (physical memory
// in use) and I/O (the disks' active time) as whole percents, Network in Mbps (10^6 bit/s), one
// decimal below 100 and "0" at 0. The title alone while the total is unknown or its read failed;
// nullopt for a column without a total.
[[nodiscard]] std::optional<std::wstring> HeaderTotalText(snapshot::ProcessColumn column,
                                                          const controllers::ProcessesState& state,
                                                          const HeaderWords& words);

}  // namespace qi::ui
