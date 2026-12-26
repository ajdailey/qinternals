#include "qi/ui/check_list.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <string>

#include "qi/common/visible_text.h"

namespace qi::ui {

void PrepareChoiceList(HWND list, bool checks) {
  static_cast<void>(ListView_SetExtendedListViewStyle(
      list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | (checks ? LVS_EX_CHECKBOXES : 0)));
}

void AddChoiceColumn(HWND list, int width) {
  LVCOLUMNW column{};
  column.mask = LVCF_WIDTH;
  column.cx = width;
  static_cast<void>(
      ListView_InsertColumn(list, Header_GetItemCount(ListView_GetHeader(list)), &column));
}

void AddChoice(HWND list, const std::wstring& text) {
  std::wstring copy = VisibleText(text);
  LVITEMW item{};
  item.mask = LVIF_TEXT;
  item.iItem = ListView_GetItemCount(list);
  item.pszText = copy.data();
  static_cast<void>(ListView_InsertItem(list, &item));
}

}  // namespace qi::ui
