#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "qi/common/process_key.h"
#include "qi/names/handle_name.h"
#include "qi/query/regex_error.h"
#include "qi/services/handle_service.h"
#include "qi/ui/icons.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {

class Win32Dispatcher;

// The words the handle lists' cells use, loaded once from the string table.
struct HandleCellWords {
  std::array<std::wstring, names::kNameReasonCount> reasons;  // Empty for kNone.
  std::wstring exited;                                        // A holder the process list lacks.
  std::wstring withheld;  // An object address the system withholds.

  [[nodiscard]] static HandleCellWords Load();
};

// The columns of the Handles tab and of the lower pane, by subitem, with their width at 96 DPI.
struct HandleListColumn {
  services::HandleColumn column;
  int title;  // String id.
  int width;
  int format;  // LVCFMT_LEFT or LVCFMT_RIGHT.
};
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
// `time` in local time as 08:14:02; blank when it cannot be converted.
[[nodiscard]] std::wstring TimeOfDayText(std::chrono::system_clock::time_point time);
// Why `error` refuses a pattern, as the Find bar shows it.
[[nodiscard]] std::wstring PatternErrorText(const query::RegexError& error);

// A row's identity across a sort, a refresh and a requery: the holder, the handle value and the
// object address.
struct HandleRowKey {
  ProcessKey process;
  std::uint64_t handle = 0;
  std::uint64_t object = 0;

  friend bool operator==(const HandleRowKey&, const HandleRowKey&) = default;
};

// The row shown at a display index of a handle list; null past the end.
using HandleRowAt = std::function<const services::FoundHandle*(int index)>;

// The selected row and the top row of a handle list by identity, read before its rows or their
// order change and restored after, so the selection and the scroll stay on the same handles.
class HandleListAnchor {
 public:
  [[nodiscard]] static HandleListAnchor Read(HWND list, const HandleRowAt& row_at);
  // Among `count` rows: selects the row with the selected identity, or none while it is absent,
  // and scrolls the row with the top identity back to the top. Each identity found is restored
  // once and forgotten, so a later call, as rows arrive, restores only what was missing. A later
  // call searches only the rows past those an earlier one searched: rows must only be appended in
  // between.
  void Restore(HWND list, int count, const HandleRowAt& row_at);
  // True when nothing is left to restore.
  [[nodiscard]] bool done() const noexcept { return !selected_ && !top_; }

 private:
  std::optional<HandleRowKey> selected_;
  std::optional<HandleRowKey> top_;
  int searched_ = 0;  // The rows Restore has searched.
};

// WM_CONTEXTMENU's point, in screen coordinates; (-1, -1) for the keyboard's.
[[nodiscard]] POINT ContextMenuPoint(LPARAM lparam) noexcept;
// The row of `list` a WM_CONTEXTMENU at `screen` is for, which it selects: the one under the
// pointer, or for the keyboard's the selected one, under whose label `screen` then moves. -1 for
// none.
[[nodiscard]] int ContextMenuRow(HWND list, POINT& screen);
// The Handle context menu at `screen`, owned by `owner`: Copy Name puts `name` on the clipboard,
// a UI task of `dispatcher`. The menu's loop runs nested in the caller's, untimed.
void ShowHandleMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen, bool copy_enabled,
                    const std::wstring& name);

// Gives the report list `list` the `columns`, their widths scaled to `dpi`; on a later call, only
// the widths.
void AddHandleColumns(HWND list, std::span<const HandleListColumn> columns, UINT dpi);
// Gives the header item of `sorted` its arrow (descending or not) and removes every other one.
void ShowHandleSortArrow(HWND list, std::span<const HandleListColumn> columns,
                         const std::optional<services::HandleOrder>& sorted);

}  // namespace qi::ui
