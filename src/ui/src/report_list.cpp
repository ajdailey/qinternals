#include "qi/ui/report_list.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/visible_text.h"
#include "qi/ui/strings.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

// Display rows `first` up to, not including, `end`.
struct RowRange {
  int first = 0;
  int end = 0;
};

// The display index of `key` in `rows`; -1 when absent.
[[nodiscard]] int IndexOf(const ListRowKey& key, RowRange rows, const ListRowKeyAt& key_at) {
  for (int i = rows.first; i < rows.end; ++i) {
    if (key_at(i) == key) {
      return i;
    }
  }
  return -1;
}

}  // namespace

HWND CreateReportList(HWND parent, int id) {
  const HWND list =
      CreateWindowExW(0, WC_LISTVIEWW, L"",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                          LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
                      0, 0, 0, 0, parent, std::bit_cast<HMENU>(static_cast<std::intptr_t>(id)),
                      GetModuleHandleW(nullptr), nullptr);
  if (list != nullptr) {
    static_cast<void>(ListView_SetExtendedListViewStyle(
        list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_SUBITEMIMAGES));
  }
  return list;
}

bool HasReportColumns(HWND list) {
  const HWND header = ListView_GetHeader(list);
  return header != nullptr && Header_GetItemCount(header) > 0;
}

void SetReportColumn(HWND list, int subitem, const ColumnHead& head, UINT dpi, bool added) {
  const int width = MulDiv(head.width, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
  if (added) {
    static_cast<void>(ListView_SetColumnWidth(list, subitem, width));
    return;
  }
  std::wstring title = Text(head.title);
  LVCOLUMNW item{};
  item.mask = LVCF_FMT | LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
  item.fmt = head.format;
  item.cx = width;
  item.pszText = title.data();
  item.iSubItem = subitem;
  static_cast<void>(ListView_InsertColumn(list, subitem, &item));
}

void ShowSortArrow(HWND list, const SortArrow& arrow) {
  const HWND header = ListView_GetHeader(list);
  for (int i = 0; i < Header_GetItemCount(header); ++i) {
    HDITEMW item{};
    item.mask = HDI_FORMAT;
    static_cast<void>(Header_GetItem(header, i, &item));
    const int shown = item.fmt;
    item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
    if (i == arrow.subitem) {
      item.fmt |= arrow.descending ? HDF_SORTDOWN : HDF_SORTUP;
    }
    if (item.fmt != shown) {
      static_cast<void>(Header_SetItem(header, i, &item));
    }
  }
}

ListAnchor ListAnchor::Read(HWND list, const ListRowKeyAt& key_at) {
  ListAnchor anchor;
  anchor.selected_ = key_at(ListView_GetNextItem(list, -1, LVNI_SELECTED));
  anchor.top_ = key_at(ListView_GetTopIndex(list));
  return anchor;
}

void ListAnchor::Restore(HWND list, int count, const ListRowKeyAt& key_at) {
  constexpr UINT kState = LVIS_SELECTED | LVIS_FOCUSED;
  if (selected_) {
    // The old index names another row: no selection until the identity is found.
    const int selected = IndexOf(*selected_, {.first = searched_, .end = count}, key_at);
    if (selected != ListView_GetNextItem(list, -1, LVNI_SELECTED)) {
      ListView_SetItemState(list, -1, 0, kState);
      if (selected >= 0) {
        ListView_SetItemState(list, selected, kState, kState);
      }
    }
    if (selected >= 0) {
      selected_.reset();
    }
  }
  const int top = top_ ? IndexOf(*top_, {.first = searched_, .end = count}, key_at) : -1;
  RECT item{.left = LVIR_BOUNDS, .top = 0, .right = 0, .bottom = 0};
  if (top >= 0 && SendMessageW(list, LVM_GETITEMRECT, 0, std::bit_cast<LPARAM>(&item)) != FALSE) {
    const int rows = top - ListView_GetTopIndex(list);
    static_cast<void>(ListView_Scroll(list, 0, rows * (item.bottom - item.top)));
    top_.reset();
  }
  // A top row found but not scrolled to is searched for again from its index.
  searched_ = std::max(searched_, top_ && top >= 0 ? top : count);
}

void SetItemText(LVITEMW& item, std::wstring_view text) {
  if (item.pszText == nullptr || item.cchTextMax <= 0) {
    return;
  }
  const std::span<wchar_t> buffer(item.pszText, static_cast<std::size_t>(item.cchTextMax));
  const std::span<wchar_t> shown = buffer.first(std::min(text.size(), buffer.size() - 1));
  std::ranges::copy(text.substr(0, shown.size()), shown.begin());
  MarkHidden(shown);  // Of the shown part only: a list asks for each row while it paints.
  buffer.subspan(shown.size()).front() = L'\0';
}

POINT ContextMenuPoint(LPARAM lparam) noexcept {
  constexpr unsigned kLowWordMask = 0xFFFF;
  constexpr unsigned kHighWordShift = 16;
  // Signed: a point on a monitor left of or above the primary one is negative.
  return POINT{.x = static_cast<short>(lparam & kLowWordMask),
               .y = static_cast<short>((lparam >> kHighWordShift) & kLowWordMask)};
}

int ContextMenuRow(HWND list, POINT& screen) {
  int index = ListView_GetNextItem(list, -1, LVNI_SELECTED);
  if (screen.x != -1 || screen.y != -1) {
    LVHITTESTINFO hit{};
    hit.pt = screen;
    static_cast<void>(ScreenToClient(list, &hit.pt));
    index = ListView_HitTest(list, &hit);
    if (index >= 0) {
      ListView_SetItemState(list, index, LVIS_SELECTED | LVIS_FOCUSED,
                            LVIS_SELECTED | LVIS_FOCUSED);
    }
  } else if (index >= 0) {
    RECT item{.left = LVIR_LABEL, .top = 0, .right = 0, .bottom = 0};
    static_cast<void>(SendMessageW(list, LVM_GETITEMRECT, static_cast<WPARAM>(index),
                                   std::bit_cast<LPARAM>(&item)));
    screen = POINT{.x = item.left, .y = item.bottom};
    static_cast<void>(ClientToScreen(list, &screen));
  }
  return index;
}

void ShowContextMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen,
                     std::span<const ContextItem> items) {
  const wil::unique_hmenu menu(CreatePopupMenu());
  if (!menu) {
    return;
  }
  UINT id = 0;
  for (const ContextItem& item : items) {
    static_cast<void>(AppendMenuW(menu.get(), MF_STRING | (item.enabled ? MF_ENABLED : MF_GRAYED),
                                  ++id,
                                  (item.label.empty() ? Text(item.text) : item.label).c_str()));
  }
  const int chosen = TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x,
                                      screen.y, owner, nullptr);
  if (chosen > 0 && std::cmp_less_equal(chosen, items.size())) {
    const ContextItem& item = *(items.begin() + (chosen - 1));
    const UiTask timed(dispatcher, item.task);
    item.run();
  }
}

}  // namespace qi::ui
