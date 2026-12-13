#include "qi/ui/handle_cells.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ratio>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "qi/names/handle_name.h"
#include "qi/query/regex_error.h"
#include "qi/services/handle_service.h"
#include "qi/ui/dialog.h"
#include "qi/ui/icons.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using services::HandleColumn;

// The handle types with an icon of their own, as the type table names them.
constexpr std::array<std::pair<std::wstring_view, UiIcon>, 10> kTypeIcons{{
    {L"File", UiIcon::kHandleFile},
    {L"Directory", UiIcon::kHandleDirectory},
    {L"Key", UiIcon::kHandleKey},
    {L"Process", UiIcon::kHandleProcess},
    {L"Thread", UiIcon::kHandleThread},
    {L"Event", UiIcon::kHandleEvent},
    {L"Mutant", UiIcon::kHandleMutant},
    {L"Section", UiIcon::kHandleSection},
    {L"Token", UiIcon::kHandleToken},
    {L"ALPC Port", UiIcon::kHandleAlpcPort},
}};

}  // namespace

HandleCellWords HandleCellWords::Load() {
  HandleCellWords words;
  for (std::size_t i = 1; i < words.reasons.size(); ++i) {
    words.reasons.at(i) = Text(IDS_HANDLE_REASON_PENDING_IO + static_cast<int>(i) - 1);
  }
  words.exited = Text(IDS_CELL_EXITED);
  words.withheld = Text(IDS_HANDLE_OBJECT_WITHHELD);
  return words;
}

std::wstring HandleReasonText(const services::FoundHandle& row, const HandleCellWords& words) {
  if (row.reason == names::NameReason::kNone) {
    return {};
  }
  const std::wstring& pattern = words.reasons.at(static_cast<std::size_t>(row.reason));
  if (row.reason != names::NameReason::kFailed) {
    return pattern;
  }
  try {
    return std::vformat(pattern, std::make_wformat_args(row.detail));
  } catch (const std::format_error&) {
    return pattern;
  }
}

std::wstring HandleCellText(const services::FoundHandle& row, HandleColumn column, bool nt_paths,
                            const HandleCellWords& words) {
  switch (column) {
    case HandleColumn::kProcess:
      return row.process_name.empty() ? words.exited : row.process_name;
    case HandleColumn::kPid:
      return std::to_wstring(row.process.pid);
    case HandleColumn::kHandle:
      return std::format(L"0x{:X}", row.handle);
    case HandleColumn::kType:
      return row.type;
    case HandleColumn::kName: {
      const std::wstring& name = nt_paths ? row.nt_name : row.name;
      return name.empty() ? HandleReasonText(row, words) : name;
    }
    case HandleColumn::kAccess:
      return std::format(L"0x{:08X}", row.access);
    case HandleColumn::kObject:
      return row.object == 0 ? words.withheld : std::format(L"0x{:016X}", row.object);
  }
  return {};
}

UiIcon HandleTypeIcon(std::wstring_view type) noexcept {
  for (const auto& [name, icon] : kTypeIcons) {
    if (name == type) {
      return icon;
    }
  }
  return UiIcon::kHandleOther;
}

std::wstring TimeOfDayText(std::chrono::system_clock::time_point time) {
  // FILETIME counts 100 ns intervals from 1601-01-01; system_clock counts from 1970-01-01.
  constexpr std::int64_t kFrom1601 = 116444736000000000;
  constexpr unsigned kHighShift = 32;
  constexpr std::uint64_t kLowMask = 0xFFFFFFFFU;
  constexpr std::intmax_t kTicksPerSecond = 10'000'000;
  using Ticks = std::chrono::duration<std::int64_t, std::ratio<1, kTicksPerSecond>>;
  const auto ticks = static_cast<std::uint64_t>(
      std::chrono::duration_cast<Ticks>(time.time_since_epoch()).count() + kFrom1601);
  const FILETIME file{.dwLowDateTime = static_cast<DWORD>(ticks & kLowMask),
                      .dwHighDateTime = static_cast<DWORD>(ticks >> kHighShift)};
  SYSTEMTIME utc{};
  SYSTEMTIME local{};
  if (FileTimeToSystemTime(&file, &utc) == FALSE ||
      SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local) == FALSE) {
    return {};
  }
  return std::format(L"{:02}:{:02}:{:02}", local.wHour, local.wMinute, local.wSecond);
}

std::wstring PatternErrorText(const query::RegexError& error) {
  return Format(IDS_HANDLES_PATTERN_INVALID,
                Text(IDS_HANDLES_PATTERN_PARENTHESIS + static_cast<int>(error.problem)),
                error.offset + 1);
}

namespace {

[[nodiscard]] HandleRowKey KeyOf(const services::FoundHandle& row) noexcept {
  return HandleRowKey{.process = row.process, .handle = row.handle, .object = row.object};
}

[[nodiscard]] std::optional<HandleRowKey> KeyAt(int index, const HandleRowAt& row_at) {
  const services::FoundHandle* row = index >= 0 ? row_at(index) : nullptr;
  return row != nullptr ? std::optional(KeyOf(*row)) : std::nullopt;
}

// Display rows `first` up to, not including, `end`.
struct RowRange {
  int first = 0;
  int end = 0;
};

// The display index of `key` in `rows`; -1 when absent.
[[nodiscard]] int IndexOf(const HandleRowKey& key, RowRange rows, const HandleRowAt& row_at) {
  for (int i = rows.first; i < rows.end; ++i) {
    if (const services::FoundHandle* row = row_at(i); row != nullptr && KeyOf(*row) == key) {
      return i;
    }
  }
  return -1;
}

}  // namespace

HandleListAnchor HandleListAnchor::Read(HWND list, const HandleRowAt& row_at) {
  HandleListAnchor anchor;
  anchor.selected_ = KeyAt(ListView_GetNextItem(list, -1, LVNI_SELECTED), row_at);
  anchor.top_ = KeyAt(ListView_GetTopIndex(list), row_at);
  return anchor;
}

void HandleListAnchor::Restore(HWND list, int count, const HandleRowAt& row_at) {
  constexpr UINT kState = LVIS_SELECTED | LVIS_FOCUSED;
  if (selected_) {
    // The old index names another row: no selection until the identity is found.
    const int selected = IndexOf(*selected_, {.first = searched_, .end = count}, row_at);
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
  const int top = top_ ? IndexOf(*top_, {.first = searched_, .end = count}, row_at) : -1;
  RECT item{.left = LVIR_BOUNDS, .top = 0, .right = 0, .bottom = 0};
  if (top >= 0 && SendMessageW(list, LVM_GETITEMRECT, 0, std::bit_cast<LPARAM>(&item)) != FALSE) {
    const int rows = top - ListView_GetTopIndex(list);
    static_cast<void>(ListView_Scroll(list, 0, rows * (item.bottom - item.top)));
    top_.reset();
  }
  // A top row found but not scrolled to is searched for again from its index.
  searched_ = std::max(searched_, top_ && top >= 0 ? top : count);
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

void ShowHandleMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen, bool copy_enabled,
                    const std::wstring& name) {
  constexpr UINT kCopyNameId = 1;
  const wil::unique_hmenu menu(CreatePopupMenu());
  if (!menu) {
    return;
  }
  static_cast<void>(AppendMenuW(menu.get(), MF_STRING | (copy_enabled ? MF_ENABLED : MF_GRAYED),
                                kCopyNameId, Text(IDS_MENU_COPY_NAME).c_str()));
  if (std::cmp_equal(TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x,
                                      screen.y, owner, nullptr),
                     kCopyNameId)) {
    const UiTask timed(dispatcher, L"Copy Name");
    static_cast<void>(CopyText(owner, name));
  }
}

void AddHandleColumns(HWND list, std::span<const HandleListColumn> columns, UINT dpi) {
  const HWND header = ListView_GetHeader(list);
  const bool added = header != nullptr && Header_GetItemCount(header) > 0;
  int subitem = 0;
  for (const HandleListColumn& column : columns) {
    const int width = MulDiv(column.width, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
    if (added) {
      static_cast<void>(ListView_SetColumnWidth(list, subitem, width));
    } else {
      std::wstring title = Text(column.title);
      LVCOLUMNW item{};
      item.mask = LVCF_FMT | LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
      item.fmt = column.format;
      item.cx = width;
      item.pszText = title.data();
      item.iSubItem = subitem;
      static_cast<void>(ListView_InsertColumn(list, subitem, &item));
    }
    ++subitem;
  }
}

void ShowHandleSortArrow(HWND list, std::span<const HandleListColumn> columns,
                         const std::optional<services::HandleOrder>& sorted) {
  const HWND header = ListView_GetHeader(list);
  int index = 0;
  for (const HandleListColumn& column : columns) {
    HDITEMW item{};
    item.mask = HDI_FORMAT;
    static_cast<void>(Header_GetItem(header, index, &item));
    const int shown = item.fmt;
    item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
    if (sorted && sorted->column == column.column) {
      item.fmt |= sorted->descending ? HDF_SORTDOWN : HDF_SORTUP;
    }
    if (item.fmt != shown) {
      static_cast<void>(Header_SetItem(header, index, &item));
    }
    ++index;
  }
}

}  // namespace qi::ui
