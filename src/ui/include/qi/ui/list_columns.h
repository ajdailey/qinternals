#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <cstddef>
#include <optional>
#include <vector>

#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/network_columns.h"

namespace qi::ui {

// A list's columns as a layout with a column chooser: snapshot::ColumnLayout for the process list,
// snapshot::NetworkLayout for the Network tab. The layout's fixed column (Layout::kFixed) is the
// list's subitem 0, the only one that draws an indent and icons, wherever the layout shows it: the
// header's display order follows the layout, the subitem order does not. Each column's header and
// alignment come from ListColumnOf. UI thread only.
template <typename Layout>
class ListColumnsOf {
 public:
  using Column = typename Layout::ColumnId;

  // Gives `list` the columns of `layout`, their widths scaled to `dpi`: deletes, adds, resizes and
  // reorders only what differs, then redraws the list once. Nothing when it has them.
  void Apply(HWND list, const Layout& layout, UINT dpi);
  // The layout `list` shows now, after a header drag or a width change. A column dragged outside
  // the narrowest and the widest width (snapshot::kNarrowestColumn, kWidestColumn) gets that one.
  [[nodiscard]] Layout Read(HWND list);

  // The column of a subitem; nullopt past the last.
  [[nodiscard]] std::optional<Column> At(int subitem) const;
  // The subitem of a column; -1 for one not shown.
  [[nodiscard]] int IndexOf(Column column) const;
  [[nodiscard]] int count() const noexcept { return static_cast<int>(columns_.size()); }

 private:
  void DeleteHidden(HWND list, const Layout& layout);
  // Adds `column` as the last subitem, or gives it its width.
  void Place(HWND list, Column column, int pixels);
  // The subitems of `list` in display order.
  [[nodiscard]] std::vector<int> Order(HWND list) const;

  std::vector<Column> columns_;  // By subitem.
  std::optional<Layout> applied_;
  UINT dpi_ = 0;
};

using ListColumns = ListColumnsOf<snapshot::ColumnLayout>;
using NetworkListColumns = ListColumnsOf<snapshot::NetworkLayout>;
extern template class ListColumnsOf<snapshot::ColumnLayout>;
extern template class ListColumnsOf<snapshot::NetworkLayout>;

}  // namespace qi::ui
