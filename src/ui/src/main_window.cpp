#include "qi/ui/main_window.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cwchar>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "main_window_parts.h"
#include "qi/ui/icons.h"
#include "qi/ui/metrics.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/window.h"
#include "qi/workers/operation.h"

namespace qi::ui {
namespace {

using detail::Id;

constexpr const wchar_t* kMainClass = L"QInternalsMain";
constexpr SIZE kDefaultSize{.cx = 1200, .cy = 800};  // Logical pixels.
// At 96 DPI: a search tab with the banner and its controls wrapped keeps rows to read.
constexpr SIZE kMinimumSize{.cx = 480, .cy = 480};
constexpr int kTabsId = 300;
constexpr int kNoticeId = 302;
constexpr int kPausedId = 304;
constexpr unsigned kLowWordMask = 0xFFFF;

[[nodiscard]] HMENU MenuId(int id) noexcept {
  return std::bit_cast<HMENU>(static_cast<std::intptr_t>(id));
}

// The default window rectangle: kDefaultSize at the system DPI, inside the primary work area.
[[nodiscard]] RECT DefaultRect() {
  RECT work{};
  static_cast<void>(SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0));
  const auto dpi = static_cast<int>(GetDpiForSystem());
  const int width = std::min(MulDiv(kDefaultSize.cx, dpi, USER_DEFAULT_SCREEN_DPI),
                             static_cast<int>(work.right - work.left));
  const int height = std::min(MulDiv(kDefaultSize.cy, dpi, USER_DEFAULT_SCREEN_DPI),
                              static_cast<int>(work.bottom - work.top));
  const int left = work.left + (((work.right - work.left) - width) / 2);
  const int top = work.top + (((work.bottom - work.top) - height) / 2);
  return RECT{.left = left, .top = top, .right = left + width, .bottom = top + height};
}

}  // namespace

MainWindow::MainWindow(MainWindowContext context)
    : Window(*context.dialogs.dispatcher),
      context_(std::move(context)),
      processes_page_(
          context_.dialogs, *context_.workers, context_.columns,
          [this](const controllers::ProcessesState& state) { ShowProcessesState(state); }),
      handles_page_(
          context_.dialogs, *context_.workers,
          [this] { return processes_page_.rows() ? processes_page_.rows()->processes : nullptr; },
          [this](const controllers::HandlesState& state) { ShowHandlesState(state); },
          [this](const services::HandleQuery& query) { FindInModules(query); }),
      modules_page_(
          context_.dialogs, *context_.workers,
          [this] { return processes_page_.rows() ? processes_page_.rows()->processes : nullptr; },
          [this](const controllers::ModulesState& state) { ShowModulesState(state); },
          FileLocation()),
      handles_pane_(
          context_.dialogs,
          [this] { return processes_page_.rows() ? processes_page_.rows()->processes : nullptr; }),
      modules_pane_(
          context_.dialogs,
          [this] { return processes_page_.rows() ? processes_page_.rows()->processes : nullptr; },
          [this](const controllers::ProcessModulesState& state) {
            process_modules_state_ = state;
            UpdateCounts();
          },
          FileLocation()),
      network_page_(context_.dialogs, *context_.workers,
                    [this](const controllers::NetworkState& state) { ShowNetworkState(state); }),
      banner_(context_.dialogs, {.restart =
                                     [this] {
                                       if (shell_ != nullptr) {
                                         shell_->RestartAsAdministrator();
                                       }
                                     },
                                 .hide =
                                     [this] {
                                       if (shell_ != nullptr) {
                                         shell_->HideBanner();
                                       }
                                     }}),
      dialogs_(context_.dialogs, *context_.colors),
      symbols_(
          context_.dialogs, [this] { return hwnd(); },
          [this](const controllers::SymbolsState& state) { ShowSymbolsState(state); }) {}

MainWindow::~MainWindow() {
  log_window_.reset();
  about_.reset();
  if (notice_timer_ != 0) {
    context_.dialogs.dispatcher->Cancel(notice_timer_);
  }
}

bool MainWindow::Create() {
  if (!Window::Create(kMainClass, WS_EX_CONTROLPARENT, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                      Text(IDS_WINDOW_TITLE), nullptr, DefaultRect())) {
    return false;
  }
  metrics_ = Metrics::For(hwnd());
  icons_ = std::move(context_.start_icons);
  if (!icons_) {
    icons_ =
        std::make_unique<IconCache>(metrics_.icon);  // No start-up icons: none to show meanwhile.
  } else if (icons_->side() != metrics_.icon) {
    RequestIcons(metrics_.icon);  // A scale changed since sign-in.
  }
  window_icons_ = SetWindowIcons(hwnd(), std::move(context_.start_window_icons));
  if (!CreateMenus()) {
    return false;
  }
  if (!processes_page_.Create(hwnd())) {
    return false;
  }
  CreateChildren();
  std::vector<ACCEL> keys(detail::kShortcuts.begin(), detail::kShortcuts.end());
  for (std::size_t i = 0; i < kTabCount; ++i) {
    keys.push_back(ACCEL{.fVirt = FCONTROL | FVIRTKEY,
                         .key = static_cast<WORD>(L'1' + i),
                         .cmd = static_cast<WORD>(Id(CommandId::kTab1) + i)});
  }
  accelerators_.reset(CreateAcceleratorTableW(keys.data(), static_cast<int>(keys.size())));
  Layout();
  return true;
}

void MainWindow::Attach(
    controllers::ShellController& shell, controllers::LogController& log,
    controllers::AboutController& about, controllers::ProcessesController& processes,
    controllers::HandlesController& handles, controllers::ProcessHandlesController& process_handles,
    controllers::ModulesController& modules, controllers::ProcessModulesController& process_modules,
    controllers::NetworkController& network, controllers::SignaturesController& signatures) {
  shell_ = &shell;
  log_ = &log;
  about_controller_ = &about;
  processes_ = &processes;
  handles_ = &handles;
  process_handles_ = &process_handles;
  modules_ = &modules;
  process_modules_ = &process_modules;
  network_ = &network;
  processes_page_.Attach(processes);
  network_page_.Attach(network);
  handles_page_.Attach(handles);
  modules_page_.Attach(modules);
  modules_pane_.Attach(process_modules);
  AttachSignatures(signatures);
  dialogs_.Attach(processes, hwnd());
}

void MainWindow::Show(int show_command) {
  NoteFocus(processes_page_.list());  // The first activation gives it the focus.
  ShowTopLevel(show_command);
  static_cast<void>(UpdateWindow(hwnd()));
  // Made after the first show, each in a task of its own, so the open stays under the UI task
  // limit: the lower pane, then the names, which nothing reads before the window shows.
  Defer(L"lower pane", [this] {
    first_shown_ = true;
    if (Accepting()) {
      PlaceLowerPane();
    }
  });
  Defer(L"accessible names", [this] {
    processes_page_.NameControls();
    handles_page_.NameControls();
    modules_page_.NameControls();
    handles_pane_.NameControls();
    modules_pane_.NameControls();
    network_page_.NameControls();
    names_ = std::make_unique<AccessibleNames>();
    names_->Live(notice_);  // A result that shows nowhere else is read out.
  });
}

void MainWindow::CreateChildren() {
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  CreateToolbar();
  tabs_ =
      CreateWindowExW(0, WC_TABCONTROLW, L"",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | TCS_FOCUSONBUTTONDOWN,
                      0, 0, 0, 0, hwnd(), MenuId(kTabsId), instance, nullptr);
  for (std::size_t i = 0; i < kTabCount; ++i) {
    std::wstring name = Text(detail::kTabNames.at(i));
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = name.data();
    static_cast<void>(TabCtrl_InsertItem(tabs_, static_cast<int>(i), &item));
  }
  // Created before the tab strip: after it in the Tab order.
  pages_.front() = processes_page_.hwnd();
  static_cast<void>(
      SetWindowPos(pages_.front(), tabs_, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
  CreateCounters();
  notice_ = CreateWindowExW(
      0, L"STATIC", L"",
      WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS | SS_CENTERIMAGE | SS_NOTIFY,
      0, 0, 0, 0, hwnd(), MenuId(kNoticeId), instance, nullptr);
  background_ =
      CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd(),
                      MenuId(Id(CommandId::kBackgroundTasks)), instance, nullptr);
  paused_ = CreateWindowExW(0, L"STATIC", Text(IDS_STATUS_PAUSED).c_str(),
                            WS_CHILD | SS_RIGHT | SS_NOPREFIX | SS_CENTERIMAGE, 0, 0, 0, 0, hwnd(),
                            MenuId(kPausedId), instance, nullptr);
  new_warnings_ = CreateWindowExW(0, L"BUTTON", Text(IDS_STATUS_NEW_WARNINGS).c_str(),
                                  WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd(),
                                  MenuId(Id(CommandId::kNewWarnings)), instance, nullptr);
  SetChildFonts(hwnd(), metrics_.font.get());
  // First: the icon list starts with it instead of one loaded here.
  processes_page_.SetProgramIcon(icons_->Icon(UiIcon::kProgram, context_.dialogs.theme->dark()));
  processes_page_.SetMetrics(metrics_);
  ApplyIcons();
  SelectTab(0);
}

bool MainWindow::PreTranslate(MSG& message) {
  if (hwnd() == nullptr) {
    return false;
  }
  const HWND root = GetAncestor(message.hwnd, GA_ROOT);
  if (root == hwnd() &&
      (handles_page_.PreTranslate(message) || modules_page_.PreTranslate(message))) {
    return true;
  }
  if (root == hwnd() && !FocusTakes(message) &&
      (RepeatsShortcut(message) ||
       TranslateAcceleratorW(hwnd(), accelerators_.get(), &message) != 0)) {
    return true;
  }
  const bool ours = root == hwnd() || (log_window_ && root == log_window_->hwnd()) ||
                    (about_ && OwnerChain(root).Contains(about_->hwnd())) ||
                    (dialogs_.open() != nullptr && root == dialogs_.open()->hwnd()) ||
                    (symbols_.dialog() != nullptr && root == symbols_.dialog()->hwnd());
  return ours && root != nullptr && IsDialogMessageW(root, &message) != FALSE;
}

void MainWindow::CloseWindow() {
  trigger_ = workers::Trigger::kFileExit;
  static_cast<void>(PostMessageW(hwnd(), WM_CLOSE, 0, 0));
}

void MainWindow::Quit(workers::Trigger trigger) {
  if (quitting_) {
    return;
  }
  quitting_ = true;
  trigger_ = trigger;
  for (const workers::OperationHandle& build : icon_builds_) {
    build.Cancel();
  }
  // Shutdown step 1 for the views' controllers: every command disabled, no result applied.
  if (shell_ != nullptr) {
    shell_->Stop();
    log_->Stop();
    about_controller_->Stop();
    processes_->Stop();
    handles_->Stop();
    process_handles_->Stop();
    modules_->Stop();
    process_modules_->Stop();
    network_->Stop();
    signatures_->Stop();
  }
  if (symbols_controller_ != nullptr) {
    symbols_controller_->Stop();
  }
  processes_page_.Close();
  handles_page_.Close();
  modules_page_.Close();
  handles_pane_.Close();
  modules_pane_.Close();
  network_page_.Close();
  names_.reset();
  dialogs_.Close();
  symbols_.Close();
  about_.reset();
  log_window_.reset();
}

void MainWindow::OnCommand(CommandId id) {
  if (shell_ == nullptr || OnNetworkCommand(id) || OnProcessesCommand(id) || OnHandlesCommand(id) ||
      OnSignaturesCommand(id) || OnSymbolsCommand(id)) {
    return;
  }
  switch (id) {
    case CommandId::kExit:
      shell_->Exit();
      break;
    case CommandId::kRestartAsAdministrator:
      shell_->RestartAsAdministrator();
      break;
    case CommandId::kThemeLight:
      shell_->SelectTheme(services::ThemeChoice::kLight);
      break;
    case CommandId::kThemeDark:
      shell_->SelectTheme(services::ThemeChoice::kDark);
      break;
    case CommandId::kThemeSystem:
      shell_->SelectTheme(services::ThemeChoice::kSystem);
      break;
    case CommandId::kShowLog:
    case CommandId::kNewWarnings:
      log_->ShowLog();
      break;
    case CommandId::kDebugLogFile:
      log_->ToggleDebugLogFile();
      break;
    case CommandId::kOpenLogFolder:
      log_->OpenLogFolder();
      break;
    case CommandId::kSaveDiagnostics:
      log_->SaveDiagnostics();
      break;
    case CommandId::kAbout:
      about_controller_->Open();
      break;
    case CommandId::kTab1:
    case CommandId::kTab2:
    case CommandId::kTab3:
    case CommandId::kTab4:
    case CommandId::kTab5:
      SelectTab(Id(id) - Id(CommandId::kTab1));
      break;
    default:
      break;  // A toolbar command of a later batch: its button stays disabled.
  }
}

LRESULT MainWindow::OnNotify(LPARAM lparam) {
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  if (header.hwndFrom == toolbar_ && header.code == NM_CUSTOMDRAW) {
    return OnToolbarDraw(*std::bit_cast<NMTBCUSTOMDRAW*>(lparam));
  }
  if (header.code == TBN_GETINFOTIPW || header.code == TTN_GETDISPINFOW) {
    const UINT_PTR id = header.code == TBN_GETINFOTIPW
                            ? std::bit_cast<const NMTBGETINFOTIPW*>(lparam)->iItem
                            : header.idFrom;
    const auto tool = std::ranges::find(detail::kTools, static_cast<WORD>(id),
                                        [](const detail::Tool& t) { return Id(t.id); });
    if (tool == detail::kTools.end()) {
      return 0;
    }
    // The tip's text lives in a static buffer: the control copies it before the next notice.
    static std::wstring tip;
    tip = Text(tool->tip);
    if (header.code == TBN_GETINFOTIPW) {
      auto* info = std::bit_cast<NMTBGETINFOTIPW*>(lparam);
      static_cast<void>(wcsncpy_s(info->pszText, static_cast<std::size_t>(info->cchTextMax),
                                  tip.c_str(), _TRUNCATE));
    } else {
      std::bit_cast<NMTTDISPINFOW*>(lparam)->lpszText = tip.data();
    }
    return 0;
  }
  if (header.hwndFrom == tabs_ && header.code == TCN_SELCHANGE) {
    SelectTab(TabCtrl_GetCurSel(tabs_));
  }
  return 0;
}

LRESULT MainWindow::OnToolbarDraw(NMTBCUSTOMDRAW& draw) const {
  const Palette& palette = context_.dialogs.theme->palette();
  if (!palette.dark) {
    return CDRF_DODEFAULT;
  }
  if (draw.nmcd.dwDrawStage == CDDS_PREPAINT) {
    static_cast<void>(
        FillRect(draw.nmcd.hdc, &draw.nmcd.rc, context_.dialogs.theme->window_brush()));
    return CDRF_NOTIFYITEMDRAW;
  }
  if (draw.nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
    draw.clrText = palette.text;
    draw.clrBtnFace = palette.window;
    draw.clrHighlightHotTrack = palette.hot;
    const LRESULT reply = TBCDRF_HILITEHOTTRACK | TBCDRF_NOEDGES | TBCDRF_USECDCOLORS;
    if ((draw.nmcd.uItemState & CDIS_CHECKED) != 0) {
      const wil::unique_hbrush checked(CreateSolidBrush(palette.selected));
      static_cast<void>(FillRect(draw.nmcd.hdc, &draw.nmcd.rc, checked.get()));
      return reply | TBCDRF_NOBACKGROUND;  // Pause Updates while paused.
    }
    return reply;
  }
  return CDRF_DODEFAULT;
}

LRESULT MainWindow::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dialogs.dispatcher;
  switch (message) {
    case WM_SIZE: {
      const UiTask timed(dispatcher, L"WM_SIZE");
      if (const bool minimized = wparam == SIZE_MINIMIZED; minimized != minimized_) {
        minimized_ = minimized;
        ShowBoundViews();
      }
      Layout();
      return 0;
    }
    case WM_COMMAND: {
      const auto command = static_cast<CommandId>(wparam & kLowWordMask);
      if (command == CommandId::kBackgroundTasks) {
        ShowTasksMenu();  // Not timed: the menu's modal loop runs inside.
        return 0;
      }
      const UiTask timed(dispatcher, L"WM_COMMAND");
      OnCommand(command);
      return 0;
    }
    case WM_NOTIFY: {
      const UiTask timed(dispatcher, L"WM_NOTIFY");
      return OnNotify(lparam);
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX: {
      const auto reply = context_.dialogs.theme->ControlColor(message, std::bit_cast<HDC>(wparam),
                                                              std::bit_cast<HWND>(lparam));
      return reply ? *reply : DefWindowProcW(hwnd(), message, wparam, lparam);
    }
    case WM_ERASEBKGND: {
      RECT client{};
      static_cast<void>(GetClientRect(hwnd(), &client));
      static_cast<void>(
          FillRect(std::bit_cast<HDC>(wparam), &client, context_.dialogs.theme->window_brush()));
      return 1;
    }
    case WM_ACTIVATE:
      if (OnActivate(wparam)) {
        return 0;
      }
      break;
    case WM_SETCURSOR:
      if (context_.dialogs.busy->OnSetCursor(lparam)) {
        return TRUE;
      }
      break;
    case WM_DPICHANGED: {
      const UiTask timed(dispatcher, L"WM_DPICHANGED");
      OnDpiChanged(static_cast<UINT>(wparam & kLowWordMask), *std::bit_cast<const RECT*>(lparam));
      return 0;
    }
    case WM_SETTINGCHANGE:
      // Windows names the changed area; ImmersiveColorSet is the app mode.
      if (lparam != 0 && shell_ != nullptr &&
          std::wcscmp(std::bit_cast<const wchar_t*>(lparam), L"ImmersiveColorSet") == 0) {
        const UiTask timed(dispatcher, L"WM_SETTINGCHANGE");
        shell_->AppModeChanged();
      }
      break;
    case WM_GETMINMAXINFO: {
      auto* limits = std::bit_cast<MINMAXINFO*>(lparam);
      limits->ptMinTrackSize =
          POINT{.x = Scale(hwnd(), kMinimumSize.cx), .y = Scale(hwnd(), kMinimumSize.cy)};
      return 0;
    }
    case WM_CLOSE:
      Quit(trigger_);
      static_cast<void>(DestroyWindow(hwnd()));
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      if (wparam != FALSE) {
        try {
          Quit(workers::Trigger::kEndSession);
        } catch (...) {
          dispatcher.Failed(L"WM_ENDSESSION");  // The shutdown still runs.
        }
        if (context_.end_session) {
          // Windows ends the process when this message returns: the shutdown runs first.
          context_.end_session(workers::Trigger::kEndSession);
        }
      }
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd(), message, wparam, lparam);
}

}  // namespace qi::ui
