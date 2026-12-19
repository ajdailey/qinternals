#include "processes_view_setting.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/services/settings_service.h"
#include "qi/settings/settings.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"

namespace qi::services::detail {
namespace {

using settings::Settings;
using snapshot::ColumnLayout;
using snapshot::HighlightCategory;
using snapshot::HighlightPalette;
using snapshot::ProcessColumn;
using snapshot::ShownColumn;
using snapshot::SortDirection;

template <typename Value>
using Named = std::pair<std::wstring_view, Value>;

// The names qinternals.conf holds: a changed one loses the choices saved under it.
constexpr std::array<Named<ProcessColumn>, snapshot::kProcessColumnCount> kColumnNames{{
    {L"name", ProcessColumn::kName},
    {L"pid", ProcessColumn::kPid},
    {L"cpu", ProcessColumn::kCpu},
    {L"private_bytes", ProcessColumn::kPrivateBytes},
    {L"working_set", ProcessColumn::kWorkingSet},
    {L"io", ProcessColumn::kIo},
    {L"user", ProcessColumn::kUser},
    {L"gdi_objects", ProcessColumn::kGdiObjects},
    {L"user_objects", ProcessColumn::kUserObjects},
    {L"description", ProcessColumn::kDescription},
    {L"company", ProcessColumn::kCompany},
    {L"version", ProcessColumn::kVersion},
    {L"signer", ProcessColumn::kSigner},
    {L"image_path", ProcessColumn::kImagePath},
    {L"start_time", ProcessColumn::kStartTime},
    {L"parent_pid", ProcessColumn::kParentPid},
    {L"threads", ProcessColumn::kThreads},
    {L"handles", ProcessColumn::kHandles},
    {L"session", ProcessColumn::kSession},
    {L"base_priority", ProcessColumn::kBasePriority},
    {L"kernel_time", ProcessColumn::kKernelTime},
    {L"user_time", ProcessColumn::kUserTime},
    {L"page_faults", ProcessColumn::kPageFaults},
    {L"peak_working_set", ProcessColumn::kPeakWorkingSet},
    {L"private_working_set", ProcessColumn::kPrivateWorkingSet},
    {L"virtual_size", ProcessColumn::kVirtualSize},
    {L"read_operations", ProcessColumn::kReadOperations},
    {L"write_operations", ProcessColumn::kWriteOperations},
    {L"other_operations", ProcessColumn::kOtherOperations},
    {L"read_bytes", ProcessColumn::kReadBytes},
    {L"write_bytes", ProcessColumn::kWriteBytes},
    {L"other_bytes", ProcessColumn::kOtherBytes},
    {L"job", ProcessColumn::kJob},
    {L"package", ProcessColumn::kPackage},
    {L"protection", ProcessColumn::kProtection},
    {L"services", ProcessColumn::kServices},
    {L"suspended", ProcessColumn::kSuspended},
}};
constexpr std::array<Named<HighlightCategory>, snapshot::kHighlightCategories.size()>
    kCategoryNames{{
        {L"exiting", HighlightCategory::kExiting},
        {L"new", HighlightCategory::kNew},
        {L"suspended", HighlightCategory::kSuspended},
        {L"protected", HighlightCategory::kProtected},
        {L"packed", HighlightCategory::kPacked},
        {L"packaged", HighlightCategory::kPackaged},
        {L"job", HighlightCategory::kJob},
        {L"service", HighlightCategory::kService},
        {L"dotnet", HighlightCategory::kDotNet},
        {L"own", HighlightCategory::kOwn},
    }};
constexpr std::wstring_view kTree = L"tree";
constexpr std::wstring_view kAscending = L"asc";
constexpr std::wstring_view kDescending = L"desc";
constexpr std::wstring_view kHandles = L"handles";
constexpr std::wstring_view kModules = L"modules";
constexpr std::wstring_view kTrue = L"true";
constexpr std::wstring_view kFalse = L"false";

[[nodiscard]] std::optional<ProcessColumn> ColumnNamed(std::wstring_view name) {
  const auto found = std::ranges::find(kColumnNames, name, &Named<ProcessColumn>::first);
  return found == kColumnNames.end() ? std::nullopt : std::optional(found->second);
}

[[nodiscard]] std::wstring_view NameOf(ProcessColumn column) {
  return std::ranges::find(kColumnNames, column, &Named<ProcessColumn>::second)->first;
}

// All of `text` as a number in `base`; nullopt for anything else in it.
[[nodiscard]] std::optional<std::uint32_t> NumberOf(std::wstring_view text, int base) {
  std::string digits;
  for (const wchar_t c : text) {
    if (c > L'z') {
      return std::nullopt;
    }
    digits.push_back(static_cast<char>(c));
  }
  std::uint32_t number = 0;
  const char* const end = std::to_address(digits.end());
  const auto [stopped, error] = std::from_chars(std::to_address(digits.begin()), end, number, base);
  return error == std::errc() && stopped == end ? std::optional(number) : std::nullopt;
}

// `text` cut at its first `separator`; the second part is empty without one.
[[nodiscard]] std::pair<std::wstring_view, std::wstring_view> Cut(std::wstring_view text,
                                                                  wchar_t separator) {
  const std::size_t at = text.find(separator);
  return at == std::wstring_view::npos ? std::pair(text, std::wstring_view())
                                       : std::pair(text.substr(0, at), text.substr(at + 1));
}

// <column>:<width>, the columns in order, between commas.
[[nodiscard]] std::wstring TextOf(const ColumnLayout& layout) {
  std::wstring text;
  for (const ShownColumn& shown : layout.columns()) {
    text.append(text.empty() ? L"" : L",")
        .append(std::format(L"{}:{}", NameOf(shown.column), shown.width));
  }
  return text;
}

// A column this version does not know is left out; nullopt when none is left.
[[nodiscard]] std::optional<ColumnLayout> LayoutOf(std::wstring_view text) {
  constexpr int kDecimal = 10;
  std::vector<ShownColumn> columns;
  while (!text.empty()) {
    const auto [one, rest] = Cut(text, L',');
    text = rest;
    const auto [name, width] = Cut(one, L':');
    const std::optional<ProcessColumn> column = ColumnNamed(name);
    const std::optional<std::uint32_t> pixels = NumberOf(width, kDecimal);
    if (column && pixels) {
      columns.push_back({.column = *column,
                         .width = static_cast<int>(std::min(
                             *pixels, static_cast<std::uint32_t>(snapshot::kWidestColumn)))});
    }
  }
  return columns.empty() ? std::nullopt : std::optional<ColumnLayout>(std::in_place, columns);
}

[[nodiscard]] snapshot::ProcessOrder OrderOf(std::wstring_view text) {
  const auto [name, direction] = Cut(text, L'.');
  const std::optional<ProcessColumn> column = ColumnNamed(name);
  if (!column || (direction != kAscending && direction != kDescending)) {
    return {};
  }
  return {.layout = snapshot::ProcessLayout::kFlat,
          .column = *column,
          .direction =
              direction == kDescending ? SortDirection::kDescending : SortDirection::kAscending};
}

[[nodiscard]] std::wstring TextOf(const snapshot::ProcessOrder& order) {
  if (order.layout == snapshot::ProcessLayout::kTree) {
    return std::wstring(kTree);
  }
  return std::format(L"{}.{}", NameOf(order.column),
                     order.direction == SortDirection::kDescending ? kDescending : kAscending);
}

[[nodiscard]] std::wstring ColorKey(std::wstring_view category, bool dark) {
  return std::format(L"{}.{}.{}", settings::kProcessesHighlightKey, category,
                     dark ? L"dark" : L"light");
}

[[nodiscard]] std::wstring SwitchKey(std::wstring_view category) {
  return std::format(L"{}.{}", settings::kProcessesHighlightKey, category);
}

[[nodiscard]] HighlightPalette HighlightsOf(const Settings& settings) {
  constexpr std::size_t kColorLength = 7;  // #rrggbb
  constexpr int kHex = 16;
  HighlightPalette palette;
  for (const auto& [name, category] : kCategoryNames) {
    const std::optional<std::wstring> on = settings.Value(SwitchKey(name));
    if (on == kTrue || on == kFalse) {
      palette.Switch(category, on == kTrue);
    }
    for (const bool dark : {false, true}) {
      const std::wstring text = settings.Value(ColorKey(name, dark)).value_or(std::wstring());
      const std::optional<std::uint32_t> color =
          text.size() == kColorLength && text.front() == L'#'
              ? NumberOf(std::wstring_view(text).substr(1), kHex)
              : std::nullopt;
      if (color) {
        palette.SetColor(category, dark, *color);
      }
    }
  }
  return palette;
}

// A switch or a color at its default is saved as no key, so a later version's default shows.
[[nodiscard]] Settings WithHighlights(Settings settings, const HighlightPalette& palette) {
  for (const auto& [name, category] : kCategoryNames) {
    const std::wstring switch_key = SwitchKey(name);
    const bool on = palette.on(category);
    settings = on == HighlightPalette::DefaultOn(category)
                   ? settings.WithoutValue(switch_key)
                   : settings.WithValue(switch_key, on ? kTrue : kFalse);
    for (const bool dark : {false, true}) {
      const std::wstring color_key = ColorKey(name, dark);
      const snapshot::Rgb color = palette.color(category, dark);
      settings = color == HighlightPalette::DefaultColor(category, dark)
                     ? settings.WithoutValue(color_key)
                     : settings.WithValue(color_key, std::format(L"#{:06x}", color));
    }
  }
  return settings;
}

[[nodiscard]] std::chrono::milliseconds IntervalOf(const std::wstring& text) {
  const auto found =
      std::ranges::find_if(kUpdateIntervals, [&text](std::chrono::milliseconds interval) {
        return text == std::to_wstring(interval.count());
      });
  return found == kUpdateIntervals.end() ? kDefaultUpdateInterval : *found;
}

}  // namespace

ProcessesViewChoice ProcessesViewOf(const Settings& settings) {
  const auto text = [&settings](std::wstring_view key) {
    return settings.Value(key).value_or(std::wstring());
  };
  ProcessesViewChoice choice;
  choice.order = OrderOf(text(settings::kProcessesOrderKey));
  choice.show_pseudo_rows = text(settings::kProcessesPseudoRowsKey) != kFalse;
  choice.columns = LayoutOf(text(settings::kProcessesColumnsKey)).value_or(ColumnLayout());
  for (const std::wstring& set : settings.List(settings::kProcessesColumnSetsKey)) {
    // <columns> <name>: a column list holds no space, and a name can.
    const auto [columns, name] = Cut(set, L' ');
    const std::wstring clean = snapshot::CleanSetName(name);
    if (const std::optional<ColumnLayout> layout = LayoutOf(columns); layout && !clean.empty()) {
      choice.column_sets = snapshot::Saved(std::move(choice.column_sets), clean, *layout);
    }
  }
  choice.highlights = HighlightsOf(settings);
  choice.heatmap = text(settings::kProcessesHeatmapKey) == kTrue;
  choice.interval = IntervalOf(text(settings::kProcessesIntervalKey));
  choice.lower_pane = text(settings::kProcessesLowerPaneKey) != kFalse;
  choice.lower_view = text(settings::kProcessesLowerViewKey) == kModules ? LowerView::kModules
                                                                         : LowerView::kHandles;
  return choice;
}

Settings WithProcessesView(const Settings& settings, const ProcessesViewChoice& choice) {
  std::vector<std::wstring> sets;
  sets.reserve(choice.column_sets.size());
  for (const snapshot::NamedColumns& set : choice.column_sets) {
    sets.push_back(std::format(L"{} {}", TextOf(set.columns), set.name));
  }
  // The default layout has no key: a later build's defaults reach it.
  const Settings columns =
      choice.columns == ColumnLayout()
          ? settings.WithoutValue(settings::kProcessesColumnsKey)
          : settings.WithValue(settings::kProcessesColumnsKey, TextOf(choice.columns));
  return WithHighlights(
      columns.WithValue(settings::kProcessesOrderKey, TextOf(choice.order))
          .WithValue(settings::kProcessesPseudoRowsKey, choice.show_pseudo_rows ? kTrue : kFalse)
          .WithList(settings::kProcessesColumnSetsKey, sets)
          .WithValue(settings::kProcessesHeatmapKey, choice.heatmap ? kTrue : kFalse)
          .WithValue(settings::kProcessesIntervalKey, std::to_wstring(choice.interval.count()))
          .WithValue(settings::kProcessesLowerPaneKey, choice.lower_pane ? kTrue : kFalse)
          .WithValue(settings::kProcessesLowerViewKey,
                     choice.lower_view == LowerView::kModules ? kModules : kHandles),
      choice.highlights);
}

}  // namespace qi::services::detail
