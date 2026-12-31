#pragma once

// What the handle and module lists share: their columns, the sort arrow, the rows kept selected and
// on top while the rows change, and their context menus.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "qi/common/process_key.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

// A column of a report list, by subitem, with its width at 96 DPI. `Column` is the service's enum
// the list sorts by.
template <typename Column>
struct ReportColumn {
  Column column;
  int title;  // String id.
  int width;
  int format;  // LVCFMT_LEFT or LVCFMT_RIGHT.
};

// Creates a virtual report list in `parent`, with no columns; null on failure.
[[nodiscard]] HWND CreateReportList(HWND parent, int id);

// A ReportColumn without its column.
struct ColumnHead {
  int title;
  int width;
  int format;
};
// Gives `list` one more column at `subitem`, its width scaled to `dpi`, or, when it is `added`
// already, only that width.
void SetReportColumn(HWND list, int subitem, const ColumnHead& head, UINT dpi, bool added);
// Whether `list` has its columns.
[[nodiscard]] bool HasReportColumns(HWND list);

// Gives `list` its `columns`, their widths scaled to `dpi`; on a later call, only the widths.
template <typename Column, std::size_t N>
void SetReportColumns(HWND list, const std::array<ReportColumn<Column>, N>& columns, UINT dpi) {
  const bool added = HasReportColumns(list);
  int subitem = 0;
  for (const ReportColumn<Column>& column : columns) {
    SetReportColumn(list, subitem++,
                    {.title = column.title, .width = column.width, .format = column.format}, dpi,
                    added);
  }
}

// The column of `subitem`; nullopt past the end.
template <typename Column, std::size_t N>
[[nodiscard]] std::optional<Column> ColumnOf(const std::array<ReportColumn<Column>, N>& columns,
                                             int subitem) {
  return subitem >= 0 && static_cast<std::size_t>(subitem) < N
             ? std::optional<Column>(columns.at(static_cast<std::size_t>(subitem)).column)
             : std::nullopt;
}

// The column a list is sorted by, as its header shows it.
struct SortArrow {
  int subitem = -1;  // -1: none.
  bool descending = false;

  friend bool operator==(const SortArrow&, const SortArrow&) = default;
};
// The arrow of `order`, a service's order over `columns`.
template <typename Column, std::size_t N, typename Order>
[[nodiscard]] SortArrow ArrowOf(const std::array<ReportColumn<Column>, N>& columns,
                                const std::optional<Order>& order) {
  for (std::size_t i = 0; order && i < N; ++i) {
    if (columns.at(i).column == order->column) {
      return {.subitem = static_cast<int>(i), .descending = order->descending};
    }
  }
  return {};
}
// Gives the header item of `arrow` its arrow and removes every other one.
void ShowSortArrow(HWND list, const SortArrow& arrow);

// A row's identity across a sort, a refresh and a requery: its process and two figures that name it
// there (a handle value and its object address; a module's base and size).
struct ListRowKey {
  ProcessKey process;
  std::uint64_t id = 0;
  std::uint64_t other = 0;

  friend bool operator==(const ListRowKey&, const ListRowKey&) = default;
};

// The identity of the row shown at a display index; nullopt past the end.
using ListRowKeyAt = std::function<std::optional<ListRowKey>(int index)>;

// The selected row and the top row of a list by identity, read before its rows or their order
// change and restored after, so the selection and the scroll stay on the same rows.
class ListAnchor {
 public:
  [[nodiscard]] static ListAnchor Read(HWND list, const ListRowKeyAt& key_at);
  // Among `count` rows: selects the row with the selected identity, or none while it is absent,
  // and scrolls the row with the top identity back to the top. Each identity found is restored
  // once and forgotten, so a later call, as rows arrive, restores only what was missing. A later
  // call searches only the rows past those an earlier one searched: rows must only be appended in
  // between.
  void Restore(HWND list, int count, const ListRowKeyAt& key_at);
  // True when nothing is left to restore.
  [[nodiscard]] bool done() const noexcept { return !selected_ && !top_; }

 private:
  std::optional<ListRowKey> selected_;
  std::optional<ListRowKey> top_;
  int searched_ = 0;  // The rows Restore has searched.
};

// A cell of a list: its row in the result, and its column.
struct ListCell {
  std::size_t row = 0;
  int subitem = 0;
};

// Copies `text`, cut to fit and with its hidden characters as marks (MarkHidden), into the buffer
// an LVN_GETDISPINFO `item` gives for its text.
void SetItemText(LVITEMW& item, std::wstring_view text);

// WM_CONTEXTMENU's point, in screen coordinates; (-1, -1) for the keyboard's.
[[nodiscard]] POINT ContextMenuPoint(LPARAM lparam) noexcept;
// The row of `list` a WM_CONTEXTMENU at `screen` is for, which it selects: the one under the
// pointer, or for the keyboard's the selected one, under whose label `screen` then moves. -1 for
// none.
[[nodiscard]] int ContextMenuRow(HWND list, POINT& screen);

// One item of a context menu.
struct ContextItem {
  int text = 0;  // String id.
  bool enabled = true;
  TaskName task;  // The UI task `run` is timed as.
  std::function<void()> run;
  std::wstring label{};  // Shown instead of `text` when not empty.
};
// A context menu of `items` at `screen`, owned by `owner`. The item chosen runs as a UI task of
// `dispatcher`; the menu's loop runs nested in the caller's, untimed.
void ShowContextMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen,
                     std::span<const ContextItem> items);

}  // namespace qi::ui
