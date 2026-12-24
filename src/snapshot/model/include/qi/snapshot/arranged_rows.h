#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/dotnet.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/snapshot/heatmap.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_activity.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {

enum class ProcessLayout : std::uint8_t { kTree, kFlat };
enum class SortDirection : std::uint8_t { kAscending, kDescending };

// How the Processes tab orders its rows: the tree, or a flat list sorted by one column.
struct ProcessOrder {
  ProcessLayout layout = ProcessLayout::kTree;
  ProcessColumn column = ProcessColumn::kName;  // kFlat only.
  SortDirection direction = SortDirection::kAscending;

  friend bool operator==(const ProcessOrder&, const ProcessOrder&) = default;
};

// The names of the pseudo rows, which the snapshot leaves empty.
struct PseudoRowNames {
  std::wstring idle;
  std::wstring interrupts;

  friend bool operator==(const PseudoRowNames&, const PseudoRowNames&) = default;
};

// What Arrange reads.
struct ArrangeRequest {
  std::shared_ptr<const ProcessSnapshot> processes;  // Null gives no rows.
  ProcessOrder order;
  // Matched without case as a substring of the shown name, the decimal PID, the shown user and the
  // image path; empty matches every row.
  std::wstring filter;
  bool show_pseudo_rows = true;  // False leaves the Idle and Interrupts rows out.
  PseudoRowNames names;
  // The snapshot shown before `processes`: a process it lacks is new, and one that has left it
  // since keeps its row, exiting. Null marks neither.
  std::shared_ptr<const ProcessSnapshot> previous;
  HighlightPalette highlights;
  std::wstring own_sid;  // This program's user, for HighlightCategory::kOwn.
  std::shared_ptr<const DotNetResults> dot_net{};  // For HighlightCategory::kDotNet; null: none.
  std::shared_ptr<const FileFactsMap> files{};     // For HighlightCategory::kPacked; null: none.
  // What a sort by a file's column compares, which can be older than `files`, so that rows do not
  // move at each answer; null: no row has a value.
  std::shared_ptr<const FileFactsMap> sort_files{};
  bool heatmap = false;  // Computes ArrangedRow::heat.
  // Physical memory available to Windows: the memory cells' scale and Memory %'s 100 percent; 0
  // leaves them unshaded and Memory % blank.
  std::uint64_t physical_bytes = 0;
  // What the counters sessions counted, for the Network and Disk columns' sort and shade; null: no
  // row has a value.
  std::shared_ptr<const ProcessTraffic> traffic{};
  std::shared_ptr<const ProcessDisk> disk{};
};

// One shown row.
struct ArrangedRow {
  std::uint32_t index = 0;  // In the rows of its snapshot (ArrangedRows::Process).
  std::uint32_t depth = 0;  // Its shown ancestors; 0 in a flat list.
  bool dimmed = false;      // An ancestor of a match that does not match the filter itself.
  bool exiting = false;     // Left `processes`: its row is the previous snapshot's.
  HighlightCategory highlight = HighlightCategory::kNone;
  HeatFractions heat;

  friend bool operator==(const ArrangedRow&, const ArrangedRow&) = default;
};

// The rows the Processes tab shows, in order. Immutable, shared with the view.
struct ArrangedRows {
  std::shared_ptr<const ProcessSnapshot> processes;
  std::shared_ptr<const ProcessSnapshot> previous;  // The request's; holds the exiting rows.
  std::vector<ArrangedRow> rows;
  std::size_t matches = 0;                          // Rows neither dimmed nor exiting.
  std::wstring filter;                              // The request's.
  std::shared_ptr<const DotNetResults> dot_net{};   // The request's.
  std::uint64_t physical_bytes = 0;                 // The request's.
  std::shared_ptr<const ProcessTraffic> traffic{};  // The request's.
  std::shared_ptr<const ProcessDisk> disk{};        // The request's.

  // The process `row`, one of `rows`, shows.
  [[nodiscard]] const ProcessRow& Process(const ArrangedRow& row) const {
    return (row.exiting ? previous : processes)->rows.at(row.index);
  }
  // Whether `process` runs .NET; null when it was not checked.
  [[nodiscard]] const Result<bool>* DotNetOf(const ProcessKey& process) const {
    return FindDotNet(dot_net.get(), process);
  }
};

// The name `row` shows: its image file name, or its pseudo row's name.
[[nodiscard]] const std::wstring& ShownName(const ProcessRow& row, const PseudoRowNames& names);
// The account name `row` shows: "DOMAIN\user", or the SID while the name is pending or when its
// lookup failed. Null for a row without a user.
[[nodiscard]] const std::wstring* ShownUser(const ProcessRow& row);

}  // namespace qi::snapshot
