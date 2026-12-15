#include "qi/ui/handle_cells.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <array>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "qi/names/handle_name.h"
#include "qi/services/handle_service.h"
#include "qi/ui/dialog.h"
#include "qi/ui/icons.h"
#include "qi/ui/report_list.h"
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
  return row.reason == names::NameReason::kFailed ? Filled(pattern, row.detail) : pattern;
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

ListRowKey HandleRowKey(const services::FoundHandle& row) noexcept {
  return {.process = row.process, .id = row.handle, .other = row.object};
}

void ShowHandleMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen, bool copy_enabled,
                    const std::wstring& name) {
  const std::array<ContextItem, 1> items{
      {{.text = IDS_MENU_COPY_NAME, .enabled = copy_enabled, .task = L"Copy Name", .run = [&] {
          static_cast<void>(CopyText(owner, name));
        }}}};
  ShowContextMenu(dispatcher, owner, screen, items);
}

}  // namespace qi::ui
