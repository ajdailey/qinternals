#include "qi/ui/lower_pane.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <bit>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "qi/controllers/handles_controller.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

constexpr const wchar_t* kPaneClass = L"QInternalsLowerPane";
constexpr int kListId = 300;

}  // namespace

LowerPane::LowerPane(const DialogContext& context, ProcessLookup processes,
                     const Identity& identity)
    : Window(*context.dispatcher),
      context_(context),
      processes_(std::move(processes)),
      identity_(identity) {}

void LowerPane::Destroy() noexcept {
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
  title_ = CreateWindowExW(
      0, L"STATIC", Text(IDS_LOWER_NO_PROCESS).c_str(),
      WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, 0, 0, 0,
      hwnd(), nullptr, GetModuleHandleW(nullptr), nullptr);
  list_ = CreateReportList(hwnd(), kListId);
  if (list_ == nullptr) {
    // Destroyed with its title: hwnd() is null again, so nothing treats the pane as made.
    static_cast<void>(DestroyWindow(hwnd()));
    title_ = nullptr;
    return false;
  }
  // What the controller showed before the pane was made.
  static_cast<void>(SendMessageW(list_, LVM_SETITEMCOUNT, RowCount(), LVSICF_NOSCROLL));
  ShowTitle();
  return true;
}

void LowerPane::SetMetrics(const Metrics& metrics) {
  gap_ = metrics.gap;
  row_ = metrics.row;
  SetColumns(metrics.dpi);
  Layout();
}

void LowerPane::NameControls() {
  if (names_ || hwnd() == nullptr) {
    return;
  }
  names_ = std::make_unique<AccessibleNames>();
  names_->Name(list_, Text(identity_.list_name));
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
  ReportOnScreen();  // More rows can be on screen.
}

void LowerPane::ReportOnScreen() {
  if (reporting_ || closed_) {
    return;
  }
  context_.dispatcher->Defer(L"visible pane rows", [this, alive = std::weak_ptr<int>(alive_)] {
    if (alive.expired()) {
      return;
    }
    reporting_ = false;
    if (!closed_ && list_ != nullptr) {
      // A row cut off at the bottom too.
      OnScreen(static_cast<std::size_t>(std::max(ListView_GetTopIndex(list_), 0)),
               static_cast<std::size_t>(std::max(ListView_GetCountPerPage(list_), 0)) + 1);
    }
  });
  reporting_ = true;
}

std::optional<std::size_t> LowerPane::RowAt(int row) const {
  return row >= 0 && std::cmp_less(row, RowCount()) ? std::optional(static_cast<std::size_t>(row))
                                                    : std::nullopt;
}

void LowerPane::ReplaceRows(const std::function<void()>& take) {
  if (list_ == nullptr) {  // Shown when the pane is made.
    take();
    return;
  }
  const ListRowKeyAt key_at = [this](int index) {
    const std::optional<std::size_t> row = RowAt(index);
    return row ? std::optional(KeyOf(*row)) : std::nullopt;
  };
  ListAnchor anchor = ListAnchor::Read(list_, key_at);
  take();
  static_cast<void>(
      SendMessageW(list_, LVM_SETITEMCOUNT, RowCount(), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL));
  anchor.Restore(list_, static_cast<int>(RowCount()), key_at);
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  ReportOnScreen();
}

void LowerPane::Render(bool cells_changed) {
  if (list_ == nullptr) {  // Shown when the pane is made.
    return;
  }
  ShowTitle();
  if (cells_changed) {
    static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  }
}

void LowerPane::ShowTitle() {
  const TitleShown shown = Titled();
  if (!shown.process) {
    static_cast<void>(SetWindowTextW(title_, Text(IDS_LOWER_NO_PROCESS).c_str()));
    return;
  }
  const std::shared_ptr<const snapshot::ProcessSnapshot> processes =
      processes_ ? processes_() : nullptr;
  const snapshot::ProcessRow* process = processes ? processes->Find(*shown.process) : nullptr;
  std::wstring text = Format(identity_.title, process != nullptr ? process->name : std::wstring(),
                             shown.process->pid);
  using controllers::SearchState;
  if (shown.search == SearchState::kSearching) {
    text.append(L"  ").append(Text(identity_.reading));
  } else if (shown.search == SearchState::kFailed) {
    text.append(L"  ").append(Format(IDS_HANDLES_FAILED, shown.failure));
  } else if (shown.search == SearchState::kDone) {
    text.append(L"  ").append(shown.count);
  }
  static_cast<void>(SetWindowTextW(title_, text.c_str()));
}

std::wstring LowerPane::DescribeRow(int row) const {
  const std::optional<std::size_t> found = RowAt(row);
  return found ? ReasonOf(*found) : std::wstring();
}

void LowerPane::OnDisplayInfo(LVITEMW& item) const {
  const std::optional<std::size_t> row = RowAt(item.iItem);
  if (!row || item.iSubItem < 0) {
    return;
  }
  if ((item.mask & LVIF_TEXT) != 0) {
    SetItemText(item, CellOf({.row = *row, .subitem = item.iSubItem}));
  }
  if ((item.mask & LVIF_IMAGE) != 0) {
    item.iImage = ImageOf({.row = *row, .subitem = item.iSubItem});
  }
}

void LowerPane::OnContextMenu(POINT screen) {
  if (const std::optional<std::size_t> row = RowAt(ContextMenuRow(list_, screen))) {
    ShowRowMenu(*row, screen);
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
      if (list_ != nullptr && header.hwndFrom == list_ && header.code == LVN_ODCACHEHINT) {
        ReportOnScreen();  // Sent before a paint with other rows on screen.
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
