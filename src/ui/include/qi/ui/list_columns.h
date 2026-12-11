#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <cstddef>
#include <optional>
#include <vector>

#include "qi/snapshot/column_layout.h"

namespace qi::ui {

// The process list's columns as a ColumnLayout. The Process column is the list's subitem 0, the
// only one that draws an indent and icons, wherever the layout shows it: the header's display order
// follows the layout, the subitem order does not. UI thread only.
class ListColumns {
 public:
  // Gives `list` the columns of `layout`, their widths scaled to `dpi`: deletes, adds, resizes and
  // reorders only what differs, then redraws the list once. Nothing when it has them.
  void Apply(HWND list, const snapshot::ColumnLayout& layout, UINT dpi);
  // The layout `list` shows now, after a header drag or a width change. A column dragged outside
  // the narrowest and the widest width (snapshot::kNarrowestColumn, kWidestColumn) gets that one.
  [[nodiscard]] snapshot::ColumnLayout Read(HWND list);

  // The column of a subitem; nullopt past the last.
  [[nodiscard]] std::optional<snapshot::ProcessColumn> At(int subitem) const;
  // The subitem of a column; -1 for one not shown.
  [[nodiscard]] int IndexOf(snapshot::ProcessColumn column) const;
  [[nodiscard]] int count() const noexcept { return static_cast<int>(columns_.size()); }

 private:
  void DeleteHidden(HWND list, const snapshot::ColumnLayout& layout);
  // Adds `column` as the last subitem, or gives it its width.
  void Place(HWND list, snapshot::ProcessColumn column, int pixels);
  // The subitems of `list` in display order.
  [[nodiscard]] std::vector<int> Order(HWND list) const;

  std::vector<snapshot::ProcessColumn> columns_;  // By subitem.
  std::optional<snapshot::ColumnLayout> applied_;
  UINT dpi_ = 0;
};

}  // namespace qi::ui
