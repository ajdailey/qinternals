#include "qi/ui/header_totals.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <optional>
#include <string>
#include <vector>

#include "qi/controllers/processes_controller.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/header_text.h"
#include "qi/ui/list_columns.h"

namespace qi::ui {
namespace {

// Longer than every header text, with its null.
constexpr int kHeaderChars = 64;

}  // namespace

void ShowHeaderTotals(HWND list, const ListColumns& columns,
                      const controllers::ProcessesState& state, const HeaderWords& words) {
  const HWND header = ListView_GetHeader(list);
  std::vector<wchar_t> shown(kHeaderChars);
  for (int subitem = 0; subitem < columns.count(); ++subitem) {
    const std::optional<snapshot::ProcessColumn> column = columns.At(subitem);
    std::optional<std::wstring> text =
        column ? HeaderTotalText(*column, state, words) : std::nullopt;
    if (!text) {
      continue;
    }
    HDITEMW item{};
    item.mask = HDI_TEXT;
    item.pszText = shown.data();
    item.cchTextMax = kHeaderChars;
    if (Header_GetItem(header, subitem, &item) != FALSE && *text == shown.data()) {
      continue;
    }
    item.pszText = text->data();
    static_cast<void>(Header_SetItem(header, subitem, &item));
  }
}

}  // namespace qi::ui
