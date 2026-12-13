#include "qi/ui/lower_pane.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/process_handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/icons.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using services::FoundHandle;
using services::HandleColumn;

constexpr const wchar_t* kPaneClass = L"QInternalsLowerPane";
constexpr int kListId = 300;

[[nodiscard]] HMENU ControlId(int id) noexcept {
  return std::bit_cast<HMENU>(static_cast<std::intptr_t>(id));
}

}  // namespace

LowerPane::LowerPane(const DialogContext& context, ProcessLookup processes,
                     std::function<void(const controllers::ProcessHandlesState&)> state_changed)
    : Window(*context.dispatcher),
      context_(context),
      processes_(std::move(processes)),
      state_changed_(std::move(state_changed)),
      words_(HandleCellWords::Load()),
      rows_(std::make_shared<const std::vector<FoundHandle>>()) {}

LowerPane::~LowerPane() {
  names_.reset();  // While the annotated controls exist.
  if (hwnd() != nullptr) {
    static_cast<void>(DestroyWindow(hwnd()));
  }
}

bool LowerPane::Create(HWND parent) {
  if (!Window::Create(kPaneClass, WS_EX_CONTROLPARENT, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                      L"", parent, RECT{})) {
    return false;
  }
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  title_ = CreateWindowExW(
      0, L"STATIC", Text(IDS_LOWER_NO_PROCESS).c_str(),
      WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, 0, 0, 0,
      hwnd(), nullptr, instance, nullptr);
  list_ = CreateWindowExW(0, WC_LISTVIEWW, L"",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                              LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
                          0, 0, 0, 0, hwnd(), ControlId(kListId), instance, nullptr);
  if (list_ == nullptr) {
    // Destroyed with its title: hwnd() is null again, so nothing treats the pane as made.
    static_cast<void>(DestroyWindow(hwnd()));
    title_ = nullptr;
    return false;
  }
  static_cast<void>(ListView_SetExtendedListViewStyle(
      list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_SUBITEMIMAGES));
  // What the controller showed before the pane was made.
  static_cast<void>(SendMessageW(list_, LVM_SETITEMCOUNT, rows_->size(), LVSICF_NOSCROLL));
  ShowTitle();
  return true;
}

void LowerPane::SetMetrics(const Metrics& metrics) {
  gap_ = metrics.gap;
  row_ = metrics.row;
  AddHandleColumns(list_, kLowerPaneColumns, metrics.dpi);
  Layout();
}

void LowerPane::SetTypeImages(HIMAGELIST images) {
  images_ = images != nullptr;
  static_cast<void>(ListView_SetImageList(list_, images, LVSIL_SMALL));
}

void LowerPane::NameControls() {
  if (names_ || hwnd() == nullptr) {
    return;
  }
  names_ = std::make_unique<AccessibleNames>();
  names_->Name(list_, Text(IDS_LOWER_LIST_NAME));
  names_->DescribeRows(list_, [this](int row) { return DescribeRow(row); });
}

void LowerPane::Layout() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int width = client.right - client.left;
  if (width == 0 || list_ == nullptr) {
    return;
  }
  static_cast<void>(MoveWindow(title_, gap_, 0, std::max(0, width - (2 * gap_)), row_, TRUE));
  static_cast<void>(
      MoveWindow(list_, 0, row_, width, std::max(0, static_cast<int>(client.bottom) - row_), TRUE));
}

void LowerPane::ShowRows(const std::shared_ptr<const std::vector<FoundHandle>>& rows) {
  if (closed_) {
    return;
  }
  if (list_ == nullptr) {  // Shown when the pane is made.
    rows_ = rows ? rows : std::make_shared<const std::vector<FoundHandle>>();
    return;
  }
  // The same handles stay selected and on top across a requery.
  const HandleRowAt row_at = [this](int index) { return RowAt(index); };
  HandleListAnchor anchor = HandleListAnchor::Read(list_, row_at);
  rows_ = rows ? rows : std::make_shared<const std::vector<FoundHandle>>();
  static_cast<void>(SendMessageW(list_, LVM_SETITEMCOUNT, rows_->size(),
                                 LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL));
  anchor.Restore(list_, static_cast<int>(rows_->size()), row_at);
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
}

void LowerPane::ShowState(const controllers::ProcessHandlesState& state) {
  if (closed_) {
    return;
  }
  const bool paths_changed = state.nt_paths != state_.nt_paths;
  state_ = state;
  if (list_ != nullptr) {  // Otherwise shown when the pane is made.
    ShowTitle();
    if (paths_changed) {
      static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
    }
  }
  if (state_changed_) {
    state_changed_(state_);
  }
}

void LowerPane::ShowTitle() {
  if (!state_.process) {
    static_cast<void>(SetWindowTextW(title_, Text(IDS_LOWER_NO_PROCESS).c_str()));
    return;
  }
  const std::shared_ptr<const snapshot::ProcessSnapshot> processes =
      processes_ ? processes_() : nullptr;
  const snapshot::ProcessRow* process = processes ? processes->Find(*state_.process) : nullptr;
  std::wstring text = Format(IDS_LOWER_TITLE, process != nullptr ? process->name : std::wstring(),
                             state_.process->pid);
  using controllers::SearchState;
  if (state_.search == SearchState::kSearching) {
    text.append(L"  ").append(Text(IDS_LOWER_SEARCHING));
  } else if (state_.search == SearchState::kFailed) {
    text.append(L"  ").append(Format(IDS_HANDLES_FAILED, state_.failure));
  } else if (state_.search == SearchState::kDone) {
    text.append(L"  ").append(state_.found == 1 ? Text(IDS_HANDLES_COUNT_ONE)
                                                : Format(IDS_HANDLES_COUNT, state_.found));
  }
  static_cast<void>(SetWindowTextW(title_, text.c_str()));
}

const FoundHandle* LowerPane::RowAt(int index) const {
  if (index < 0 || std::cmp_greater_equal(index, rows_->size())) {
    return nullptr;
  }
  return &rows_->at(static_cast<std::size_t>(index));
}

std::wstring LowerPane::CellText(int row, HandleColumn column) const {
  const FoundHandle* found = RowAt(row);
  return found != nullptr ? HandleCellText(*found, column, state_.nt_paths, words_)
                          : std::wstring();
}

std::wstring LowerPane::DescribeRow(int row) const {
  const FoundHandle* found = RowAt(row);
  if (found == nullptr) {
    return {};
  }
  const std::wstring& name = state_.nt_paths ? found->nt_name : found->name;
  return name.empty() ? HandleReasonText(*found, words_) : std::wstring();
}

void LowerPane::OnDisplayInfo(LVITEMW& item) const {
  const FoundHandle* row = RowAt(item.iItem);
  if (row == nullptr || item.iSubItem < 0 ||
      std::cmp_greater_equal(item.iSubItem, kLowerPaneColumns.size())) {
    return;
  }
  const HandleColumn column = kLowerPaneColumns.at(static_cast<std::size_t>(item.iSubItem)).column;
  if ((item.mask & LVIF_TEXT) != 0 && item.pszText != nullptr && item.cchTextMax > 0) {
    const std::wstring text = HandleCellText(*row, column, state_.nt_paths, words_);
    static_cast<void>(wcsncpy_s(item.pszText, static_cast<std::size_t>(item.cchTextMax),
                                text.c_str(), _TRUNCATE));
  }
  if ((item.mask & LVIF_IMAGE) != 0) {
    item.iImage =
        column == HandleColumn::kType && images_
            ? static_cast<int>(HandleTypeIcon(row->type)) - static_cast<int>(UiIcon::kHandleFile)
            : I_IMAGENONE;
  }
}

void LowerPane::OnContextMenu(POINT screen) {
  const int index = ContextMenuRow(list_, screen);
  if (RowAt(index) != nullptr) {
    // Read now: the rows can change while the menu is open.
    ShowHandleMenu(*context_.dispatcher, hwnd(), screen,
                   state_.enablement.enabled(controllers::ProcessHandleCommand::kCopyName),
                   CellText(index, HandleColumn::kName));
  }
}

LRESULT LowerPane::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  switch (message) {
    case WM_SIZE: {
      const UiTask timed(dispatcher, L"WM_SIZE");
      Layout();
      return 0;
    }
    case WM_NOTIFY: {
      const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
      if (list_ != nullptr && header.hwndFrom == list_ && header.code == LVN_GETDISPINFOW) {
        OnDisplayInfo(std::bit_cast<NMLVDISPINFOW*>(lparam)->item);
        return 0;
      }
      if (list_ != nullptr && header.hwndFrom == list_ && header.code == LVN_ODFINDITEMW) {
        return -1;  // Typing in the list finds no row; 0 would select the first.
      }
      break;
    }
    case WM_CONTEXTMENU:
      if (std::bit_cast<HWND>(wparam) == list_) {
        // Not timed: the menu's modal loop runs inside.
        OnContextMenu(ContextMenuPoint(lparam));
        return 0;
      }
      break;
    case WM_CTLCOLORSTATIC: {
      const auto reply = context_.theme->ControlColor(message, std::bit_cast<HDC>(wparam),
                                                      std::bit_cast<HWND>(lparam));
      return reply ? *reply : DefWindowProcW(hwnd(), message, wparam, lparam);
    }
    case WM_ERASEBKGND: {
      RECT client{};
      static_cast<void>(GetClientRect(hwnd(), &client));
      static_cast<void>(
          FillRect(std::bit_cast<HDC>(wparam), &client, context_.theme->window_brush()));
      return 1;
    }
    case WM_DESTROY:
      names_.reset();  // While the annotated controls exist.
      break;
    default:
      break;
  }
  return DefWindowProcW(hwnd(), message, wparam, lparam);
}

}  // namespace qi::ui
