// What the Network tab's list asks of the page while it paints or a client reads it: each row's
// text, colors and description, looked up in the arranged rows; the rows on screen the lookups are
// for; and the row's context menu.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <bit>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/network_controller.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/snapshot/network_columns.h"
#include "qi/ui/dialog.h"
#include "qi/ui/network_cells.h"
#include "qi/ui/network_page.h"
#include "qi/ui/report_list.h"
#include "qi/ui/row_colors.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

const services::ShownEndpoint* NetworkPage::RowAt(int index) const {
  return rows_ && index >= 0 && std::cmp_less(index, rows_->rows.size())
             ? &rows_->rows.at(static_cast<std::size_t>(index))
             : nullptr;
}

NetworkCellSource NetworkPage::Source() const {
  return {.naming = {.names = names_seen_.get(),
                     .ports = rows_ && rows_->snapshot ? &rows_->snapshot->port_names : nullptr,
                     .numeric = !state_.resolve},
          .status = state_.counters.status,
          .counters = counters_.get()};
}

std::wstring NetworkPage::CellAt(int index, snapshot::NetworkColumn column) const {
  const services::ShownEndpoint* row = RowAt(index);
  return row != nullptr ? NetworkCellText(*row, column, Source(), words_) : std::wstring();
}

std::wstring NetworkPage::DescribeRow(int index) const {
  const services::ShownEndpoint* row = RowAt(index);
  return row != nullptr ? NetworkRowDescription(*row, state_.counters.status, words_)
                        : std::wstring();
}

void NetworkPage::Reselect(const std::optional<snapshot::EndpointId>& selected) {
  int index = -1;
  if (selected && rows_) {
    const auto found = std::ranges::find_if(rows_->rows, [&selected](const auto& shown) {
      return snapshot::IdOf(shown.row) == *selected;
    });
    if (found != rows_->rows.end()) {
      index = static_cast<int>(found - rows_->rows.begin());
    }
  }
  if (index == ListView_GetNextItem(list_, -1, LVNI_SELECTED)) {
    return;
  }
  constexpr UINT kState = LVIS_SELECTED | LVIS_FOCUSED;
  ListView_SetItemState(list_, -1, 0, kState);
  if (index >= 0) {
    ListView_SetItemState(list_, index, kState, kState);
  }
}

void NetworkPage::RequestOnScreen() {
  if (on_screen_queued_) {
    return;
  }
  context_.dispatcher->Defer(L"network rows on screen", [this, alive = std::weak_ptr<int>(alive_)] {
    if (alive.expired()) {
      return;
    }
    on_screen_queued_ = false;
    // Minimized, the list shows no rows: the controller keeps the ones it last got, which a
    // restore shows again and looks up.
    if (controller_ == nullptr || IsIconic(GetAncestor(hwnd(), GA_ROOT)) != FALSE) {
      return;
    }
    const int top = ListView_GetTopIndex(list_);
    const int shown = ListView_GetCountPerPage(list_) + 1;  // A row cut off at the bottom too.
    std::vector<snapshot::IpAddress> addresses;
    for (int i = top; i < top + shown; ++i) {
      if (const services::ShownEndpoint* row = RowAt(i)) {
        addresses.push_back(row->row.remote_address);
      }
    }
    controller_->ShowOnScreen(std::move(addresses));
  });
  on_screen_queued_ = true;
}

void NetworkPage::OnContextMenu(POINT screen) {
  const int index = ContextMenuRow(list_, screen);  // Selects the row.
  const services::ShownEndpoint* shown = RowAt(index);
  if (shown == nullptr) {
    return;
  }
  // Made now: the rows can change while the menu is open.
  std::vector<snapshot::NetworkColumn> columns;
  for (const snapshot::ShownNetworkColumn& column : state_.columns.columns()) {
    columns.push_back(column.column);
  }
  const std::wstring row = NetworkRowCopy(*shown, columns, Source(), words_);
  const std::wstring address = NetworkAddressCopy(shown->row);
  const std::vector<ContextItem> items{
      {.text = IDS_BUTTON_COPY,
       .enabled = true,
       .task = L"Copy",
       .run = [this, &row] { static_cast<void>(CopyText(hwnd(), row)); }},
      {.text = IDS_MENU_COPY_ADDRESS,
       .enabled = true,
       .task = L"Copy Address",
       .run = [this, &address] { static_cast<void>(CopyText(hwnd(), address)); }}};
  ShowContextMenu(*context_.dispatcher, hwnd(), screen, items);
}

LRESULT NetworkPage::OnListNotify(LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  switch (header.code) {
    // The list asks these while it paints: each is a lookup, part of the paint's time.
    case LVN_GETDISPINFOW:
      OnDisplayInfo(std::bit_cast<NMLVDISPINFOW*>(lparam)->item);
      return 0;
    case NM_CUSTOMDRAW:
      return OnCustomDraw(*std::bit_cast<NMLVCUSTOMDRAW*>(lparam));
    case LVN_ODCACHEHINT:
      RequestOnScreen();  // Sent before a paint with other rows on screen.
      return 0;
    case LVN_COLUMNCLICK: {
      const UiTask timed(dispatcher, L"LVN_COLUMNCLICK");
      const std::optional<snapshot::NetworkColumn> column =
          columns_.At(std::bit_cast<const NMLISTVIEW*>(lparam)->iSubItem);
      if (controller_ != nullptr && column) {
        controller_->SortBy(*column);
      }
      return 0;
    }
    default:
      return 0;
  }
}

void NetworkPage::OnDisplayInfo(LVITEMW& item) const {
  const services::ShownEndpoint* row = RowAt(item.iItem);
  if (row == nullptr) {
    return;  // A row of a longer list, asked for while the count changes.
  }
  const std::optional<snapshot::NetworkColumn> column = columns_.At(item.iSubItem);
  if ((item.mask & LVIF_TEXT) != 0 && column) {
    SetItemText(item, NetworkCellText(*row, *column, Source(), words_));
  }
  if ((item.mask & LVIF_IMAGE) != 0) {
    item.iImage = 0;  // The program icon.
  }
}

LRESULT NetworkPage::OnCustomDraw(NMLVCUSTOMDRAW& draw) const {
  if (draw.nmcd.dwDrawStage == CDDS_PREPAINT) {
    return CDRF_NOTIFYITEMDRAW;
  }
  if (draw.nmcd.dwDrawStage != CDDS_ITEMPREPAINT) {
    return CDRF_DODEFAULT;
  }
  const services::ShownEndpoint* row = RowAt(static_cast<int>(draw.nmcd.dwItemSpec));
  if (row == nullptr) {
    return CDRF_DODEFAULT;
  }
  const Palette& palette = context_.theme->palette();
  const CellColors colors = NetworkRowColors(row->mark, palette);
  // Once dark, a list leaves the width of the dark theme's column lines unfilled under Light too:
  // a marked row fills its whole width first. Not under Dark, where the lines show; a selected row
  // is the list's own.
  if (!palette.dark && row->mark != services::EndpointMark::kNone &&
      ListView_GetItemState(list_, draw.nmcd.dwItemSpec, LVIS_SELECTED) == 0) {
    RECT bounds{};
    RECT label{};
    if (ListView_GetItemRect(list_, static_cast<int>(draw.nmcd.dwItemSpec), &bounds, LVIR_BOUNDS) !=
            FALSE &&
        ListView_GetItemRect(list_, static_cast<int>(draw.nmcd.dwItemSpec), &label, LVIR_LABEL) !=
            FALSE) {
      // The list fills the label itself: from its middle on, the edge at the icon stays the list's.
      bounds.left = (label.left + label.right) / 2;
      FillSolid(draw.nmcd.hdc, bounds, colors.fill);
    }
  }
  draw.clrText = colors.text;
  draw.clrTextBk = colors.fill;
  return CDRF_NEWFONT;
}

}  // namespace qi::ui
