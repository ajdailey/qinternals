#include "qi/ui/list_columns.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "qi/ui/process_cells.h"
#include "qi/ui/redraw_pause.h"
#include "qi/ui/strings.h"

namespace qi::ui {

using snapshot::ColumnLayout;
using snapshot::ProcessColumn;
using snapshot::ShownColumn;

namespace {

// A width held at 96 DPI, in pixels.
[[nodiscard]] int Pixels(int width, UINT dpi) {
  return MulDiv(width, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

}  // namespace

void ListColumns::Apply(HWND list, const ColumnLayout& layout, UINT dpi) {
  if (applied_ == layout && dpi_ == dpi) {
    return;
  }
  // Shown, the list scrolls and lays out its header after each step. The list view pauses its
  // header with itself.
  const RedrawPause pause(list);
  applied_.reset();  // A throw leaves the next call to finish.
  DeleteHidden(list, layout);
  // The Process column first: a new list's subitem 0.
  for (const bool name : {true, false}) {
    for (const ShownColumn& shown : layout.columns()) {
      if ((shown.column == ProcessColumn::kName) == name) {
        Place(list, shown.column, Pixels(shown.width, dpi));
      }
    }
  }
  std::vector<int> order;
  for (const ShownColumn& shown : layout.columns()) {
    order.push_back(IndexOf(shown.column));
  }
  if (order != Order(list)) {
    static_cast<void>(ListView_SetColumnOrderArray(list, count(), order.data()));
  }
  applied_ = layout;
  dpi_ = dpi;
}

void ListColumns::DeleteHidden(HWND list, const ColumnLayout& layout) {
  int moved = count();  // The first subitem with another index than before.
  for (int i = count() - 1; i >= 1; --i) {
    if (!layout.Shows(columns_.at(static_cast<std::size_t>(i)))) {
      static_cast<void>(ListView_DeleteColumn(list, i));
      columns_.erase(columns_.begin() + i);
      moved = i;
    }
  }
  for (int i = moved; i < count(); ++i) {
    LVCOLUMNW column{};
    column.mask = LVCF_SUBITEM;
    column.iSubItem = i;
    static_cast<void>(ListView_SetColumn(list, i, &column));
  }
}

void ListColumns::Place(HWND list, ProcessColumn column, int pixels) {
  if (const int subitem = IndexOf(column); subitem >= 0) {
    if (ListView_GetColumnWidth(list, subitem) != pixels) {
      static_cast<void>(ListView_SetColumnWidth(list, subitem, pixels));
    }
    return;
  }
  const ProcessListColumn& from = ListColumnOf(column);
  std::wstring title = Text(from.title);
  LVCOLUMNW added{};
  added.mask = LVCF_FMT | LVCF_TEXT | LVCF_SUBITEM | LVCF_WIDTH;
  added.fmt = from.format;
  added.cx = pixels;
  added.pszText = title.data();
  added.iSubItem = count();
  columns_.reserve(columns_.size() + 1);  // Throws before the list has the column.
  static_cast<void>(ListView_InsertColumn(list, count(), &added));
  columns_.push_back(column);
}

std::vector<int> ListColumns::Order(HWND list) const {
  std::vector<int> order(columns_.size());
  static_cast<void>(ListView_GetColumnOrderArray(list, count(), order.data()));
  return order;
}

ColumnLayout ListColumns::Read(HWND list) {
  std::vector<ShownColumn> shown;
  for (const int subitem : Order(list)) {
    if (const std::optional<ProcessColumn> column = At(subitem)) {
      const int width = MulDiv(ListView_GetColumnWidth(list, subitem), USER_DEFAULT_SCREEN_DPI,
                               static_cast<int>(dpi_));
      const int held = std::clamp(width, snapshot::kNarrowestColumn, snapshot::kWidestColumn);
      if (held != width) {
        static_cast<void>(ListView_SetColumnWidth(list, subitem, Pixels(held, dpi_)));
      }
      shown.push_back({.column = *column, .width = held});
    }
  }
  ColumnLayout layout(shown);
  // The list has these widths: scaled back they can differ by a pixel, so they are not set again.
  applied_ = layout;
  return layout;
}

std::optional<ProcessColumn> ListColumns::At(int subitem) const {
  return subitem >= 0 && subitem < count()
             ? std::optional(columns_.at(static_cast<std::size_t>(subitem)))
             : std::nullopt;
}

int ListColumns::IndexOf(ProcessColumn column) const {
  const auto found = std::ranges::find(columns_, column);
  return found == columns_.end() ? -1 : static_cast<int>(found - columns_.begin());
}

}  // namespace qi::ui
