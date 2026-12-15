#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <array>
#include <string>
#include <string_view>

#include "qi/names/handle_name.h"
#include "qi/services/handle_service.h"
#include "qi/ui/icons.h"
#include "qi/ui/report_list.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

// The words the handle lists' cells use, loaded once from the string table.
struct HandleCellWords {
  std::array<std::wstring, names::kNameReasonCount> reasons;  // Empty for kNone.
  std::wstring exited;                                        // A holder the process list lacks.
  std::wstring withheld;  // An object address the system withholds.

  [[nodiscard]] static HandleCellWords Load();
};

// The columns of the Handles tab and of the lower pane's Handles view.
using HandleListColumn = ReportColumn<services::HandleColumn>;
inline constexpr std::array<HandleListColumn, 5> kHandlesTabColumns{{
    {.column = services::HandleColumn::kProcess,
     .title = IDS_HANDLE_COLUMN_PROCESS,
     .width = 160,
     .format = LVCFMT_LEFT},
    {.column = services::HandleColumn::kPid,
     .title = IDS_HANDLE_COLUMN_PID,
     .width = 60,
     .format = LVCFMT_RIGHT},
    {.column = services::HandleColumn::kHandle,
     .title = IDS_HANDLE_COLUMN_HANDLE,
     .width = 70,
     .format = LVCFMT_LEFT},
    {.column = services::HandleColumn::kType,
     .title = IDS_HANDLE_COLUMN_TYPE,
     .width = 130,
     .format = LVCFMT_LEFT},
    {.column = services::HandleColumn::kName,
     .title = IDS_HANDLE_COLUMN_NAME,
     .width = 520,
     .format = LVCFMT_LEFT},
}};
inline constexpr std::array<HandleListColumn, 5> kLowerPaneColumns{{
    {.column = services::HandleColumn::kHandle,
     .title = IDS_HANDLE_COLUMN_HANDLE,
     .width = 70,
     .format = LVCFMT_LEFT},
    {.column = services::HandleColumn::kType,
     .title = IDS_HANDLE_COLUMN_TYPE,
     .width = 130,
     .format = LVCFMT_LEFT},
    {.column = services::HandleColumn::kName,
     .title = IDS_HANDLE_COLUMN_NAME,
     .width = 460,
     .format = LVCFMT_LEFT},
    {.column = services::HandleColumn::kAccess,
     .title = IDS_HANDLE_COLUMN_ACCESS,
     .width = 90,
     .format = LVCFMT_LEFT},
    {.column = services::HandleColumn::kObject,
     .title = IDS_HANDLE_COLUMN_OBJECT,
     .width = 150,
     .format = LVCFMT_LEFT},
}};

// The text of `row` in `column`: hexadecimal handle, access and object; the drive or NT form of
// the name, or the reason it has none.
[[nodiscard]] std::wstring HandleCellText(const services::FoundHandle& row,
                                          services::HandleColumn column, bool nt_paths,
                                          const HandleCellWords& words);
// The reason `row` has no name, as its cell shows it; empty for a named row.
[[nodiscard]] std::wstring HandleReasonText(const services::FoundHandle& row,
                                            const HandleCellWords& words);
// The icon of a handle type name; kHandleOther for a type without one.
[[nodiscard]] UiIcon HandleTypeIcon(std::wstring_view type) noexcept;
// The identity of `row`: the holder, the handle value and the object address.
[[nodiscard]] ListRowKey HandleRowKey(const services::FoundHandle& row) noexcept;

// The Handle context menu at `screen`, owned by `owner`: Copy Name puts `name` on the clipboard,
// a UI task of `dispatcher`. The menu's loop runs nested in the caller's, untimed.
void ShowHandleMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen, bool copy_enabled,
                    const std::wstring& name);

}  // namespace qi::ui
