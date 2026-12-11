#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {

// The columns the Processes tab offers, in the order its Columns dialog lists them; the first nine
// show by default.
enum class ProcessColumn : std::uint8_t {
  kName,
  kPid,
  kCpu,
  kPrivateBytes,
  kWorkingSet,
  kIo,
  kUser,
  kGdiObjects,
  kUserObjects,
  kImagePath,
  kStartTime,
  kParentPid,
  kThreads,
  kHandles,
  kSession,
  kBasePriority,
  kKernelTime,
  kUserTime,
  kPageFaults,
  kPeakWorkingSet,
  kPrivateWorkingSet,
  kVirtualSize,
  kReadOperations,
  kWriteOperations,
  kOtherOperations,
  kReadBytes,
  kWriteBytes,
  kOtherBytes,
  kJob,
  kPackage,
  kProtection,
  kServices,
  kSuspended,
};
inline constexpr std::size_t kProcessColumnCount = 33;
inline constexpr std::size_t kDefaultColumnCount = 9;

// One shown column and its width in pixels at 96 DPI.
struct ShownColumn {
  ProcessColumn column = ProcessColumn::kName;
  int width = 0;

  friend bool operator==(const ShownColumn&, const ShownColumn&) = default;
};
inline constexpr int kNarrowestColumn = 20;
inline constexpr int kWidestColumn = 4000;

// The columns the Processes tab shows, left to right, with their widths. An immutable value: each
// change gives another one. The Process column, which holds the tree's indent and the icons, is
// always shown.
class ColumnLayout {
 public:
  // The default columns at their default widths.
  ColumnLayout();
  // `columns` without its repeats, each width held between the narrowest and the widest; the
  // Process column goes first when it is missing.
  explicit ColumnLayout(std::span<const ShownColumn> columns);

  [[nodiscard]] const std::vector<ShownColumn>& columns() const noexcept { return columns_; }
  [[nodiscard]] bool Shows(ProcessColumn column) const;
  // Shows exactly `chosen` and the Process column: those shown stay where they are at their
  // widths, the others join at the end at their default widths.
  [[nodiscard]] ColumnLayout WithShown(std::span<const ProcessColumn> chosen) const;
  // The snapshot columns the shown ones read.
  [[nodiscard]] ColumnSet Requested() const;

  friend bool operator==(const ColumnLayout&, const ColumnLayout&) = default;

 private:
  std::vector<ShownColumn> columns_;
};

// A column set the user saved under a name.
struct NamedColumns {
  std::wstring name;
  ColumnLayout columns;

  friend bool operator==(const NamedColumns&, const NamedColumns&) = default;
};
using ColumnSets = std::vector<NamedColumns>;  // In the order they were saved.
inline constexpr std::size_t kMostColumnSets = 20;
inline constexpr std::size_t kLongestSetName = 60;

// `name` as a set can have it: without control characters, unpaired surrogates and outer spaces,
// cut at kLongestSetName. Empty when nothing is left.
[[nodiscard]] std::wstring CleanSetName(std::wstring_view name);

// Each returns the sets after the change; names are compared without case, and `name` is clean.
// Save replaces the set of that name, and changes nothing past kMostColumnSets. Rename changes
// nothing when another set has `to`.
[[nodiscard]] ColumnSets Saved(ColumnSets sets, const std::wstring& name,
                               const ColumnLayout& columns);
[[nodiscard]] ColumnSets Renamed(ColumnSets sets, const std::wstring& from, const std::wstring& to);
[[nodiscard]] ColumnSets Deleted(ColumnSets sets, const std::wstring& name);

// Why Saved or Renamed would change nothing.
enum class ColumnSetRefusal : std::uint8_t {
  kNone,       // It would not refuse.
  kTooMany,    // A new set past kMostColumnSets.
  kNameTaken,  // Another set has the new name.
};
[[nodiscard]] ColumnSetRefusal SaveRefusal(const ColumnSets& sets, const std::wstring& name);
[[nodiscard]] ColumnSetRefusal RenameRefusal(const ColumnSets& sets, const std::wstring& from,
                                             const std::wstring& to);

}  // namespace qi::snapshot
