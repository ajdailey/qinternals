#include "qi/snapshot/column_layout.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/native/text.h"

namespace qi::snapshot {
namespace {

// What a column starts as: its width at 96 DPI, and the snapshot column it reads beside the
// process list's own fields.
struct Definition {
  ProcessColumn column = ProcessColumn::kName;
  int width = 0;
  std::optional<Column> reads;
};
constexpr std::array<Definition, kProcessColumnCount> kDefinitions{{
    {.column = ProcessColumn::kName, .width = 260, .reads = std::nullopt},
    {.column = ProcessColumn::kPid, .width = 60, .reads = std::nullopt},
    {.column = ProcessColumn::kCpu, .width = 80, .reads = std::nullopt},
    {.column = ProcessColumn::kPrivateBytes, .width = 80, .reads = std::nullopt},
    {.column = ProcessColumn::kWorkingSet, .width = 80, .reads = std::nullopt},
    {.column = ProcessColumn::kIo, .width = 75, .reads = std::nullopt},
    {.column = ProcessColumn::kUser, .width = 190, .reads = Column::kUser},
    {.column = ProcessColumn::kGdiObjects, .width = 85, .reads = Column::kGuiObjects},
    {.column = ProcessColumn::kUserObjects, .width = 90, .reads = Column::kGuiObjects},
    {.column = ProcessColumn::kDescription, .width = 200, .reads = std::nullopt},
    {.column = ProcessColumn::kCompany, .width = 150, .reads = std::nullopt},
    {.column = ProcessColumn::kVersion, .width = 110, .reads = std::nullopt},
    {.column = ProcessColumn::kSigner, .width = 240, .reads = std::nullopt},
    {.column = ProcessColumn::kImagePath, .width = 320, .reads = Column::kImagePath},
    {.column = ProcessColumn::kStartTime, .width = 130, .reads = std::nullopt},
    {.column = ProcessColumn::kParentPid, .width = 75, .reads = std::nullopt},
    {.column = ProcessColumn::kThreads, .width = 60, .reads = std::nullopt},
    {.column = ProcessColumn::kHandles, .width = 65, .reads = std::nullopt},
    {.column = ProcessColumn::kSession, .width = 60, .reads = std::nullopt},
    {.column = ProcessColumn::kBasePriority, .width = 60, .reads = std::nullopt},
    {.column = ProcessColumn::kKernelTime, .width = 90, .reads = std::nullopt},
    {.column = ProcessColumn::kUserTime, .width = 90, .reads = std::nullopt},
    {.column = ProcessColumn::kPageFaults, .width = 90, .reads = std::nullopt},
    {.column = ProcessColumn::kPeakWorkingSet, .width = 95, .reads = std::nullopt},
    {.column = ProcessColumn::kPrivateWorkingSet, .width = 95, .reads = std::nullopt},
    {.column = ProcessColumn::kVirtualSize, .width = 90, .reads = std::nullopt},
    {.column = ProcessColumn::kReadOperations, .width = 80, .reads = std::nullopt},
    {.column = ProcessColumn::kWriteOperations, .width = 80, .reads = std::nullopt},
    {.column = ProcessColumn::kOtherOperations, .width = 80, .reads = std::nullopt},
    {.column = ProcessColumn::kReadBytes, .width = 85, .reads = std::nullopt},
    {.column = ProcessColumn::kWriteBytes, .width = 85, .reads = std::nullopt},
    {.column = ProcessColumn::kOtherBytes, .width = 85, .reads = std::nullopt},
    {.column = ProcessColumn::kJob, .width = 50, .reads = Column::kJob},
    {.column = ProcessColumn::kPackage, .width = 260, .reads = Column::kPackage},
    {.column = ProcessColumn::kProtection, .width = 110, .reads = Column::kProtection},
    {.column = ProcessColumn::kServices, .width = 200, .reads = Column::kServices},
    {.column = ProcessColumn::kSuspended, .width = 80, .reads = std::nullopt},
    {.column = ProcessColumn::kMemoryPercent, .width = 105, .reads = std::nullopt},
    {.column = ProcessColumn::kNetwork, .width = 150, .reads = std::nullopt},
    {.column = ProcessColumn::kDisk, .width = 115, .reads = std::nullopt},
}};

// The columns a new layout shows, left to right.
constexpr std::array<ProcessColumn, kDefaultColumnCount> kDefaultColumns{{
    ProcessColumn::kName,
    ProcessColumn::kPid,
    ProcessColumn::kCpu,
    ProcessColumn::kMemoryPercent,
    ProcessColumn::kPrivateBytes,
    ProcessColumn::kWorkingSet,
    ProcessColumn::kIo,
    ProcessColumn::kDisk,
    ProcessColumn::kNetwork,
    ProcessColumn::kUser,
    ProcessColumn::kGdiObjects,
    ProcessColumn::kUserObjects,
    ProcessColumn::kDescription,
}};

[[nodiscard]] consteval bool DefinitionsFollowTheColumns() {
  for (std::size_t i = 0; i < kDefinitions.size(); ++i) {
    if (static_cast<std::size_t>(kDefinitions.at(i).column) != i) {
      return false;
    }
  }
  return true;
}
static_assert(DefinitionsFollowTheColumns(), "one definition per ProcessColumn, in order");

[[nodiscard]] const Definition& DefinitionOf(ProcessColumn column) {
  return kDefinitions.at(static_cast<std::size_t>(column));
}

// `Sets` is ColumnSets, const or not.
template <typename Sets>
[[nodiscard]] auto FindSet(Sets& sets, const std::wstring& name) {
  return std::ranges::find_if(sets, [&name](const NamedColumns& set) {
    return native::EqualsIgnoringCase(set.name, name);
  });
}

}  // namespace

FileNeeds FileNeedsOf(ProcessColumn column) {
  return {.version = column == ProcessColumn::kDescription || column == ProcessColumn::kCompany ||
                     column == ProcessColumn::kVersion,
          .signature = column == ProcessColumn::kSigner};
}

ColumnLayout::ColumnLayout() {
  for (const ProcessColumn column : kDefaultColumns) {
    columns_.push_back({.column = column, .width = DefinitionOf(column).width});
  }
}

ColumnLayout::ColumnLayout(std::span<const ShownColumn> columns)
    : columns_(
          HeldColumns(columns, ProcessColumn::kName, DefinitionOf(ProcessColumn::kName).width)) {}

bool ColumnLayout::Shows(ProcessColumn column) const {
  return std::ranges::contains(columns_, column, &ShownColumn::column);
}

ColumnLayout ColumnLayout::WithShown(std::span<const ProcessColumn> chosen) const {
  std::vector<ShownColumn> offered;
  offered.reserve(kDefinitions.size());
  for (const Definition& definition : kDefinitions) {
    offered.push_back({.column = definition.column, .width = definition.width});
  }
  return ColumnLayout(
      ChosenColumns<ProcessColumn>(columns_, chosen, ProcessColumn::kName, offered));
}

FileNeeds ColumnLayout::Files() const {
  FileNeeds needs;
  for (const ShownColumn& shown : columns_) {
    const FileNeeds column = FileNeedsOf(shown.column);
    needs.version = needs.version || column.version;
    needs.signature = needs.signature || column.signature;
  }
  return needs;
}

ColumnSet ColumnLayout::Requested() const {
  ColumnSet requested;
  for (const ShownColumn& shown : columns_) {
    if (const std::optional<Column> reads = DefinitionOf(shown.column).reads) {
      requested = requested.With(*reads);
    }
  }
  return requested;
}

std::wstring CleanSetName(std::wstring_view name) {
  // UTF-16: the high surrogates, then the low ones.
  constexpr wchar_t kHigh = 0xD800;
  constexpr wchar_t kLow = 0xDC00;
  constexpr wchar_t kEnd = 0xE000;
  const auto high = [](wchar_t c) { return c >= kHigh && c < kLow; };
  const auto low = [](wchar_t c) { return c >= kLow && c < kEnd; };
  constexpr wchar_t kDelete = 0x7F;
  std::wstring clean;
  for (std::size_t i = 0; i < name.size() && clean.size() < kLongestSetName; ++i) {
    const wchar_t c = name.at(i);
    if (high(c) && i + 1 < name.size() && low(name.at(i + 1))) {
      if (clean.size() + 2 > kLongestSetName) {
        break;  // A pair is not cut in half.
      }
      clean.push_back(c);
      clean.push_back(name.at(++i));
    } else if (c >= L' ' && c != kDelete && !high(c) && !low(c)) {
      clean.push_back(c);
    }
  }
  const std::size_t first = clean.find_first_not_of(L' ');
  if (first == std::wstring::npos) {
    return {};
  }
  return clean.substr(first, clean.find_last_not_of(L' ') - first + 1);
}

ColumnSets Saved(ColumnSets sets, const std::wstring& name, const ColumnLayout& columns) {
  if (const auto found = FindSet(sets, name); found != sets.end()) {
    found->columns = columns;
  } else if (SaveRefusal(sets, name) == ColumnSetRefusal::kNone) {
    sets.push_back({.name = name, .columns = columns});
  }
  return sets;
}

ColumnSets Renamed(ColumnSets sets, const std::wstring& from, const std::wstring& to) {
  const auto found = FindSet(sets, from);
  if (found != sets.end() && RenameRefusal(sets, from, to) == ColumnSetRefusal::kNone) {
    found->name = to;
  }
  return sets;
}

ColumnSets Deleted(ColumnSets sets, const std::wstring& name) {
  if (const auto found = FindSet(sets, name); found != sets.end()) {
    sets.erase(found);
  }
  return sets;
}

ColumnSetRefusal SaveRefusal(const ColumnSets& sets, const std::wstring& name) {
  return sets.size() >= kMostColumnSets && FindSet(sets, name) == sets.end()
             ? ColumnSetRefusal::kTooMany
             : ColumnSetRefusal::kNone;
}

ColumnSetRefusal RenameRefusal(const ColumnSets& sets, const std::wstring& from,
                               const std::wstring& to) {
  const auto other = FindSet(sets, to);
  return other != sets.end() && other != FindSet(sets, from) ? ColumnSetRefusal::kNameTaken
                                                             : ColumnSetRefusal::kNone;
}

}  // namespace qi::snapshot
