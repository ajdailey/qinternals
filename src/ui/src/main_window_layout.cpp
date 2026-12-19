// The main window's layout: the rows at its size, the tab shown, and a new DPI.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <bit>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <utility>

#include "page_controls.h"
#include "qi/common/log_sink.h"
#include "qi/controllers/processes_controller.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/metrics.h"
#include "qi/ui/redraw_pause.h"

namespace qi::ui {

void MainWindow::Layout() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int width = client.right - client.left;
  // A CCS_NORESIZE toolbar keeps the height it is given: the first button's row, with the margin
  // above it repeated below, and never less than the button height ApplyIcons set.
  RECT first_button{};
  static_cast<void>(
      SendMessageW(toolbar_, TB_GETITEMRECT, 0, std::bit_cast<LPARAM>(&first_button)));
  const int toolbar_height =
      std::max(tool_button_, static_cast<int>(first_button.bottom + first_button.top));
  static_cast<void>(MoveWindow(toolbar_, 0, 0, width, toolbar_height, TRUE));
  // The strip alone: the pages are the tab control's siblings below it.
  RECT strip{.left = 0, .top = 0, .right = width, .bottom = 0};
  TabCtrl_AdjustRect(tabs_, TRUE, &strip);
  const int strip_height = std::max(metrics_.row, static_cast<int>(-strip.top));
  static_cast<void>(MoveWindow(tabs_, 0, toolbar_height, width, strip_height, TRUE));
  const int gap = metrics_.gap;
  const int status_top = client.bottom - metrics_.row - gap;
  int page_top = toolbar_height + strip_height;
  if (shell_state_.banner && banner_.hwnd() != nullptr) {
    static_cast<void>(MoveWindow(banner_.hwnd(), 0, page_top, width, banner_.height(), TRUE));
    page_top += banner_.height();
  }
  for (HWND page : pages_) {
    static_cast<void>(MoveWindow(page, 0, page_top, width, status_top - gap - page_top, TRUE));
  }
  LayoutStatusRow();
}

void MainWindow::LayoutStatusRow() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int gap = metrics_.gap;
  const int status_top = client.bottom - metrics_.row - gap;
  const auto shown = [](HWND part) {
    return (GetWindowLongPtrW(part, GWL_STYLE) & WS_VISIBLE) != 0;
  };
  int right = client.right - client.left - gap;
  if (shown(new_warnings_)) {
    const int button = metrics_.text * 8;
    static_cast<void>(
        MoveWindow(new_warnings_, right - button, status_top, button, metrics_.row, TRUE));
    right -= button + gap;
  }
  if (shown(background_)) {
    const int counts = metrics_.text * 10;
    static_cast<void>(
        MoveWindow(background_, right - counts, status_top, counts, metrics_.row, TRUE));
    right -= counts + gap;
  }
  if (processes_state_.updates == controllers::UpdateMode::kPaused) {
    const int paused = metrics_.text * 4;
    static_cast<void>(MoveWindow(paused_, right - paused, status_top, paused, metrics_.row, TRUE));
    right -= paused + gap;
  }
  if (network_status_ != nullptr && shown(network_status_)) {
    // As wide as its text, leaving the notice at least as much as the CPU and Commit part.
    const int least_notice = metrics_.text * 11;
    const int counts = std::min(detail::TextWidth(network_status_) + gap,
                                std::max(0, right - ((3 * gap) + (2 * least_notice))));
    static_cast<void>(
        MoveWindow(network_status_, right - counts, status_top, counts, metrics_.row, TRUE));
    right -= counts + gap;
  }
  const int figures = metrics_.text * 11;
  static_cast<void>(MoveWindow(counters_, gap, status_top, figures, metrics_.row, TRUE));
  const int notice_left = (2 * gap) + figures;
  static_cast<void>(MoveWindow(notice_, notice_left, status_top, std::max(right - notice_left, 0),
                               metrics_.row, TRUE));
}

void MainWindow::PlacePage(HWND page) {
  RECT place{};
  static_cast<void>(GetWindowRect(pages_.front(), &place));
  POINT corner{.x = place.left, .y = place.top};
  static_cast<void>(ScreenToClient(hwnd(), &corner));
  // After the Processes page, so after the tab strip and the banner in the Tab order.
  static_cast<void>(SetWindowPos(page, pages_.front(), corner.x, corner.y, place.right - place.left,
                                 place.bottom - place.top, SWP_NOACTIVATE));
}

void MainWindow::SelectTab(int index) {
  if (index != tab_) {
    ++find_focus_;  // A focus in Find still queued was for the tab left.
  }
  static_cast<void>(TabCtrl_SetCurSel(tabs_, index));
  if (HWND& page = pages_.at(static_cast<std::size_t>(index)); page == nullptr) {
    page = index == kHandlesTab   ? CreateHandlesPage()
           : index == kModulesTab ? CreateModulesPage()
           : index == kNetworkTab ? CreateNetworkPage()
                                  : nullptr;
    if (page == nullptr) {
      page = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_LEFT, 0, 0, 0, 0, hwnd(), nullptr,
                             GetModuleHandleW(nullptr), nullptr);
      PlacePage(page);
    }
  }
  for (std::size_t i = 0; i < kTabCount; ++i) {
    const HWND page = pages_.at(i);
    if (page == nullptr) {
      continue;  // Made when its tab is first selected.
    }
    const HWND focus = GetFocus();
    if (!std::cmp_equal(i, index) && focus != nullptr && IsChild(page, focus) != FALSE) {
      // No key must reach a control that does not show.
      NoteFocus();
      static_cast<void>(SetFocus(hwnd()));
    }
    static_cast<void>(ShowWindow(page, std::cmp_equal(i, index) ? SW_SHOW : SW_HIDE));
  }
  if (GetFocus() == hwnd()) {
    static_cast<void>(RestoreFocus());  // Shown again with its page.
  }
  tab_ = index;
  if (processes_ != nullptr) {
    processes_->SetVisible(index == kProcessesTab);
    ShowBoundViews();
    ShowTabMenus();
    ShowNetworkStatus();
  }
}

void MainWindow::OnDpiChanged(UINT dpi, const RECT& suggested) {
  LogSink& log = context_.dialogs.dispatcher->log();
  if (log.Enabled(LogLevel::kDebug)) {
    log.Write(LogLevel::kDebug, L"ui",
              std::format(L"WM_DPICHANGED: DPI {}, window DPI at entry {}, suggested {},{} {}x{}",
                          dpi, GetDpiForWindow(hwnd()), suggested.left, suggested.top,
                          suggested.right - suggested.left, suggested.bottom - suggested.top));
  }
  // What can throw runs before the window changes: a throw leaves it on the old fonts.
  Metrics metrics = Metrics::For(hwnd(), dpi);
  metrics_ = std::move(metrics);
  {
    // The list scrolls and lays out again at each font, width and size otherwise.
    const RedrawPause pause(processes_page_.hwnd());
    SetChildFonts(hwnd(), metrics_.font.get());
    processes_page_.SetMetrics(metrics_);
    if (handles_page_.hwnd() != nullptr) {
      handles_page_.SetMetrics(metrics_);
    }
    if (modules_page_.hwnd() != nullptr) {
      modules_page_.SetMetrics(metrics_);
    }
    if (network_page_.hwnd() != nullptr) {
      network_page_.SetMetrics(metrics_);
    }
    for (LowerPane* pane : std::initializer_list<LowerPane*>{&handles_pane_, &modules_pane_}) {
      if (pane->hwnd() != nullptr) {
        pane->SetMetrics(metrics_);
      }
    }
    if (banner_.hwnd() != nullptr) {
      banner_.SetMetrics(metrics_);
    }
    window_icons_ = SetWindowIcons(hwnd());
    static_cast<void>(SetWindowPos(
        hwnd(), nullptr, suggested.left, suggested.top, suggested.right - suggested.left,
        suggested.bottom - suggested.top, SWP_NOZORDER | SWP_NOACTIVATE));
    Layout();
  }
  // The paused page moved as a hidden window does: what it uncovered is not invalidated.
  static_cast<void>(InvalidateRect(hwnd(), nullptr, TRUE));
  RequestIcons(metrics_.icon);
}

}  // namespace qi::ui
