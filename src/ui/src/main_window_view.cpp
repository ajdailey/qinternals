// The main window's rendering: the menu bar, toolbar and icons it builds, the controllers' states
// it shows, the theme switch and the notices.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "main_window_parts.h"
#include "qi/controllers/notice.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/strings.h"
#include "qi/ui/text_window.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::ui {
namespace {

using controllers::NoticeKind;
using detail::Id;

constexpr int kToolbarId = 301;

// A square's width and height.
[[nodiscard]] LPARAM Square(int side) noexcept { return MakeLParam(side, side); }
constexpr SIZE kLogSize{.cx = 720, .cy = 480};
constexpr SIZE kAboutSize{.cx = 560, .cy = 400};

[[nodiscard]] int NoticeText(NoticeKind kind) noexcept {
  switch (kind) {
    case NoticeKind::kDarkUnavailable:
      return IDS_NOTICE_DARK_UNAVAILABLE;
    case NoticeKind::kLogFileFailed:
      return IDS_NOTICE_LOG_FILE_FAILED;
    case NoticeKind::kLogFolderFailed:
      return IDS_NOTICE_LOG_FOLDER_FAILED;
    case NoticeKind::kDiagnosticsSaved:
      return IDS_NOTICE_DIAGNOSTICS_SAVED;
    case NoticeKind::kDiagnosticsFailed:
      return IDS_NOTICE_DIAGNOSTICS_FAILED;
    case NoticeKind::kAboutFailed:
      return IDS_NOTICE_ABOUT_FAILED;
    case NoticeKind::kProjectPageFailed:
      return IDS_NOTICE_PROJECT_PAGE_FAILED;
    case NoticeKind::kRefreshFailed:
      return IDS_NOTICE_REFRESH_FAILED;
    case NoticeKind::kRestartUnsaved:
      return IDS_NOTICE_RESTART_SETTINGS;
    case NoticeKind::kRestartDeclined:
      return IDS_NOTICE_RESTART_DECLINED;
    case NoticeKind::kRestartFailed:
      return IDS_NOTICE_RESTART_FAILED;
  }
  return IDS_NOTICE_ABOUT_FAILED;
}

[[nodiscard]] const detail::MenuItem& MenuItemOf(CommandId id) {
  return *std::ranges::find(detail::kMenuItems, id, &detail::MenuItem::id);
}

}  // namespace

bool MainWindow::CreateMenus() {
  const auto append = [](HMENU menu, std::initializer_list<CommandId> items) {
    for (const CommandId id : items) {
      std::wstring text = Text(MenuItemOf(id).text);
      static_cast<void>(AppendMenuW(menu, MF_STRING, Id(id), text.c_str()));
    }
  };
  const auto popup = [&append](std::initializer_list<CommandId> items) {
    // The default style draws an item's icon in the check column, and a check or radio item shows
    // its state as its icon; MFS_CHECKED is for screen readers. MNS_NOCHECK would draw no icon, and
    // MNS_CHECKORBMP the system's check mark in place of a checked item's.
    wil::unique_hmenu menu(CreatePopupMenu());
    if (menu) {
      append(menu.get(), items);
    }
    return menu;
  };
  // A submenu joins its parent: the parent owns it once AppendMenuW succeeds.
  const auto attach = [](HMENU parent, wil::unique_hmenu& submenu, int name) {
    if (AppendMenuW(parent, MF_POPUP, std::bit_cast<UINT_PTR>(submenu.get()), Text(name).c_str()) !=
        0) {
      static_cast<void>(submenu.release());
    }
  };
  wil::unique_hmenu bar(CreateMenu());
  wil::unique_hmenu file = popup({CommandId::kRestartAsAdministrator});
  wil::unique_hmenu theme =
      popup({CommandId::kThemeLight, CommandId::kThemeDark, CommandId::kThemeSystem});
  wil::unique_hmenu view = popup({CommandId::kProcessTree, CommandId::kShowPseudoRows});
  wil::unique_hmenu sets = popup({CommandId::kSaveColumnSet, CommandId::kOrganizeColumnSets});
  wil::unique_hmenu interval =
      popup({CommandId::kInterval1, CommandId::kInterval2, CommandId::kInterval3,
             CommandId::kInterval4, CommandId::kInterval5});
  wil::unique_hmenu help = popup({CommandId::kShowLog, CommandId::kDebugLogFile,
                                  CommandId::kOpenLogFolder, CommandId::kSaveDiagnostics});
  if (!bar || !file || !theme || !view || !sets || !interval || !help) {
    return false;
  }
  static_cast<void>(AppendMenuW(file.get(), MF_SEPARATOR, 0, nullptr));
  append(file.get(), {CommandId::kExit});
  column_sets_ = sets.get();
  append(view.get(), {CommandId::kColumns});
  attach(view.get(), sets, IDS_MENU_COLUMN_SETS);
  append(view.get(), {CommandId::kHighlightColors, CommandId::kHeatmap, CommandId::kShowNtPaths});
  static_cast<void>(AppendMenuW(view.get(), MF_SEPARATOR, 0, nullptr));
  append(view.get(), {CommandId::kRefreshNow, CommandId::kPauseUpdates});
  attach(view.get(), interval, IDS_MENU_UPDATE_INTERVAL);
  static_cast<void>(AppendMenuW(view.get(), MF_SEPARATOR, 0, nullptr));
  attach(view.get(), theme, IDS_MENU_THEME);
  static_cast<void>(AppendMenuW(help.get(), MF_SEPARATOR, 0, nullptr));
  std::wstring about = Text(IDS_MENU_ABOUT);
  static_cast<void>(AppendMenuW(help.get(), MF_STRING, Id(CommandId::kAbout), about.c_str()));
  attach(bar.get(), file, IDS_MENU_FILE);
  attach(bar.get(), view, IDS_MENU_VIEW);
  AddHandlesMenus(bar.get());
  attach(bar.get(), help, IDS_MENU_HELP);
  if (SetMenu(hwnd(), bar.get()) == 0) {
    return false;
  }
  menu_ = bar.release();  // The window destroys it.
  for (const detail::MenuItem& item : detail::kMenuItems) {
    SetMenuItem(item.id, false, item.check ? std::optional<bool>(false) : std::nullopt);
  }
  return true;
}

void MainWindow::CreateToolbar() {
  toolbar_ = CreateWindowExW(
      0, TOOLBARCLASSNAMEW, L"",
      WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TBSTYLE_FLAT | TBSTYLE_LIST | TBSTYLE_TOOLTIPS |
          CCS_NODIVIDER | CCS_NORESIZE | CCS_NOPARENTALIGN,
      0, 0, 0, 0, hwnd(), std::bit_cast<HMENU>(static_cast<std::intptr_t>(kToolbarId)),
      GetModuleHandleW(nullptr), nullptr);
  static_cast<void>(SendMessageW(toolbar_, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0));
  // Icon only: mixed buttons, which need TBSTYLE_LIST, draw no text on a button without
  // BTNS_SHOWTEXT, and the text stays the accessible name. Without TBSTYLE_LIST every text draws
  // under its icon. No BTNS_AUTOSIZE, which sizes a button to its text. ApplyIcons sizes the
  // buttons once they and the font are in.
  static_cast<void>(SendMessageW(toolbar_, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS));
  std::vector<std::wstring> names;
  names.reserve(kToolCount);
  std::vector<TBBUTTON> buttons;
  for (const detail::Tool& tool : detail::kTools) {
    names.push_back(Text(tool.name));
    buttons.push_back(TBBUTTON{.iBitmap = static_cast<int>(tool.icon),
                               .idCommand = Id(tool.id),
                               .fsState = 0,
                               // Pause Updates stays pressed while paused.
                               .fsStyle = static_cast<BYTE>(
                                   tool.id == CommandId::kPauseUpdates ? BTNS_CHECK : BTNS_BUTTON),
                               .bReserved = {},
                               .dwData = 0,
                               .iString = std::bit_cast<INT_PTR>(names.back().c_str())});
  }
  static_cast<void>(SendMessageW(toolbar_, TB_ADDBUTTONSW, buttons.size(),
                                 std::bit_cast<LPARAM>(buttons.data())));
}

void MainWindow::ApplyIcons() {
  const bool dark = context_.dialogs.theme->dark();
  processes_page_.SetProgramIcon(icons_->Icon(UiIcon::kProgram, dark));
  processes_page_.SetStateImages(icons_->StateImages(dark));
  ApplyHandleIcons(dark);
  static_cast<void>(SendMessageW(toolbar_, TB_SETIMAGELIST, 0,
                                 std::bit_cast<LPARAM>(icons_->ToolbarImages(dark, false))));
  static_cast<void>(SendMessageW(toolbar_, TB_SETDISABLEDIMAGELIST, 0,
                                 std::bit_cast<LPARAM>(icons_->ToolbarImages(dark, true))));
  // Sizes last, after the buttons and the font: a new image list, added buttons and WM_SETFONT
  // each make the toolbar measure its buttons again. metrics_.dpi is the DPI WM_DPICHANGED
  // carries. The padding scales with it; the toolbar's default (7x6) does not.
  const int side = icons_->side();
  const int padding = MulDiv(kToolPadding, static_cast<int>(metrics_.dpi), USER_DEFAULT_SCREEN_DPI);
  tool_button_ = side + padding;
  static_cast<void>(SendMessageW(toolbar_, TB_SETBITMAPSIZE, 0, Square(side)));
  static_cast<void>(SendMessageW(toolbar_, TB_SETPADDING, 0, Square(padding)));
  // The square sets the button height. A mixed button's width is the icon side + 8 whatever the
  // padding, button size or TBIF_SIZE width (measured at 100% and 150%).
  static_cast<void>(SendMessageW(toolbar_, TB_SETBUTTONSIZE, 0, Square(tool_button_)));
  static_cast<void>(SendMessageW(toolbar_, TB_AUTOSIZE, 0, 0));
  for (const detail::MenuItem& item : detail::kMenuItems) {
    MENUITEMINFOW state{};
    state.cbSize = sizeof(MENUITEMINFOW);
    state.fMask = MIIM_STATE;
    static_cast<void>(GetMenuItemInfoW(menu_, Id(item.id), FALSE, &state));
    SetMenuItem(item.id, (state.fState & MFS_DISABLED) == 0,
                item.check ? std::optional<bool>((state.fState & MFS_CHECKED) != 0) : std::nullopt);
  }
  static_cast<void>(InvalidateRect(toolbar_, nullptr, TRUE));
}

void MainWindow::RequestIcons(int side) {
  const std::uint64_t generation = ++icon_generation_;
  std::erase_if(icon_builds_, [](const workers::OperationHandle& build) {
    const workers::OperationStatus status = build.status();
    return status != workers::OperationStatus::kQueued &&
           status != workers::OperationStatus::kRunning;
  });
  icon_builds_.push_back(context_.workers->Submit(
      workers::Pool::kCpu, L"icon cache",
      [this, side, generation, alive = std::weak_ptr<int>(alive_),
       dispatcher = context_.dialogs.dispatcher](const std::stop_token& stop) {
        auto icons = std::make_unique<IconCache>(side);
        if (stop.stop_requested()) {
          return;
        }
        icons->Prepare();
        // Dropped with the dispatcher closed: `icons` is destroyed on this thread.
        dispatcher->Post(L"icon cache",
                         [this, generation, alive, icons = std::move(icons)]() mutable {
                           if (!alive.expired()) {
                             SwapIcons(std::move(icons), generation);
                           }
                         });
      }));
}

void MainWindow::SwapIcons(std::unique_ptr<IconCache> icons, std::uint64_t generation) {
  ++icon_results_;
  if (generation != icon_generation_ || !Accepting() || icons == nullptr) {
    return;
  }
  // The old cache lives until every item holds the new handles; a prepared cache does not throw.
  std::swap(icons, icons_);
  ApplyIcons();
  icons.reset();
  Layout();
  ++icon_swaps_;
}

void MainWindow::SetMenuItem(CommandId id, bool enabled, std::optional<bool> checked) {
  const detail::MenuItem& item = MenuItemOf(id);
  const UiIcon icon = checked ? (*checked ? UiIcon::kChecked : UiIcon::kUnchecked) : item.icon;
  MENUITEMINFOW info{};
  info.cbSize = sizeof(MENUITEMINFOW);
  info.fMask = MIIM_STATE | MIIM_BITMAP;
  info.fState =
      (enabled ? MFS_ENABLED : MFS_DISABLED) | (checked.value_or(false) ? MFS_CHECKED : 0U);
  // Pop-up menus draw on the theme's side, so their icons take its ink.
  info.hbmpItem = icons_->MenuBitmap(icon, context_.dialogs.theme->dark(), !enabled);
  static_cast<void>(SetMenuItemInfoW(menu_, Id(id), FALSE, &info));
}

void MainWindow::SetTool(CommandId id, bool enabled) {
  static_cast<void>(SendMessageW(toolbar_, TB_ENABLEBUTTON, Id(id), enabled ? TRUE : FALSE));
}

void MainWindow::ShowShellState(const controllers::ShellState& state) {
  const bool banner_changed = state.banner != shell_state_.banner;
  shell_state_ = state;
  using controllers::ShellCommand;
  const auto& on = state.enablement;
  SetMenuItem(CommandId::kExit, on.enabled(ShellCommand::kExit), std::nullopt);
  SetMenuItem(CommandId::kThemeLight, on.enabled(ShellCommand::kThemeLight),
              state.theme == services::ThemeChoice::kLight);
  SetMenuItem(CommandId::kThemeDark, on.enabled(ShellCommand::kThemeDark),
              state.theme == services::ThemeChoice::kDark);
  SetMenuItem(CommandId::kThemeSystem, on.enabled(ShellCommand::kThemeSystem),
              state.theme == services::ThemeChoice::kSystem);
  const bool restart = on.enabled(ShellCommand::kRestartAsAdministrator);
  SetMenuItem(CommandId::kRestartAsAdministrator, restart, std::nullopt);
  if (banner_changed) {
    ShowBanner(state.banner);
  }
  if (banner_.hwnd() != nullptr) {
    banner_.SetRestartEnabled(restart);
  }
  for (const detail::Tool& tool : detail::kTools) {
    if (tool.command) {
      SetTool(tool.id, on.enabled(*tool.command));
    }
  }
  SetMenuItem(CommandId::kFindHandle, on.enabled(ShellCommand::kFindHandle), std::nullopt);
  if (dark_ != state.dark) {
    SwitchTheme(state.dark);
  }
  ShowNotice(state.notice);
  UpdateCounts();
}

void MainWindow::ShowBanner(bool shown) {
  if (shown && banner_.hwnd() == nullptr) {
    if (!banner_.Create(hwnd())) {
      context_.dialogs.dispatcher->log().Write(
          LogLevel::kWarn, L"ui",
          L"the banner was not made: File > Restart as Administrator stays");
      return;
    }
    SetChildFonts(banner_.hwnd(), metrics_.font.get());
    banner_.SetMetrics(metrics_);
    // After the tab strip in the Tab order, before the page.
    static_cast<void>(
        SetWindowPos(banner_.hwnd(), tabs_, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
    if (context_.dialogs.theme->dark()) {
      context_.dialogs.theme->Apply(hwnd());
    }
  }
  if (!shown && IsChild(banner_.hwnd(), GetFocus()) != FALSE) {
    static_cast<void>(SetFocus(tabs_));  // The focus moves on, so Tab keeps working.
  }
  static_cast<void>(ShowWindow(banner_.hwnd(), shown ? SW_SHOW : SW_HIDE));
  Layout();
}

void MainWindow::SwitchTheme(bool dark) {
  Theme& theme = *context_.dialogs.theme;
  theme.Set(dark);
  // An open pop-up keeps its old separators until it opens again: close it.
  static_cast<void>(EndMenu());
  theme.Apply(hwnd());
  // The icons and the open dialogs follow as UI tasks of their own.
  Defer(L"theme icons", [this] { ApplyIcons(); });
  Defer(L"theme dialogs", [this] {
    if (log_window_) {
      log_window_->ApplyTheme();
    }
    if (about_) {
      about_->ApplyTheme();
    }
    dialogs_.ApplyTheme();
  });
  // Last: after a throw the next state the controller publishes switches again.
  dark_ = dark;
}

void MainWindow::ShowNotice(const std::optional<controllers::Notice>& notice) {
  if (notice_timer_ != 0) {
    context_.dialogs.dispatcher->Cancel(notice_timer_);
    notice_timer_ = 0;
  }
  if (!notice) {
    static_cast<void>(SetWindowTextW(notice_, L""));
    return;
  }
  const std::wstring text = Format(NoticeText(notice->kind), notice->detail);
  static_cast<void>(SetWindowTextW(notice_, text.c_str()));
  notice_timer_ = context_.dialogs.dispatcher->After(
      kNoticeShown, L"notice timeout",
      [this, serial = notice->serial, alive = std::weak_ptr<int>(alive_)] {
        if (!alive.expired() && shell_ != nullptr) {
          notice_timer_ = 0;
          shell_->DismissNotice(serial);
        }
      });
}

void MainWindow::UpdateCounts() {
  context_.dialogs.busy->SetCount(shell_state_.busy_count + log_state_.busy_count +
                                  about_state_.busy_count + processes_state_.busy_count +
                                  handles_state_.busy_count);
  const std::size_t background = shell_state_.background_count + log_state_.background_count +
                                 handles_state_.background_count + lower_background_;
  const std::wstring text = background > 0 ? Format(IDS_STATUS_BACKGROUND, background) : L"";
  static_cast<void>(SetWindowTextW(background_, text.c_str()));
}

void MainWindow::ShowLogState(const controllers::LogState& state) {
  const bool marker_changed = state.new_warnings != log_state_.new_warnings;
  log_state_ = state;
  using controllers::LogCommand;
  const auto& on = state.enablement;
  SetMenuItem(CommandId::kShowLog, on.enabled(LogCommand::kShowLog), std::nullopt);
  SetMenuItem(CommandId::kDebugLogFile, on.enabled(LogCommand::kDebugLogFile), state.log_file);
  SetMenuItem(CommandId::kOpenLogFolder, on.enabled(LogCommand::kOpenLogFolder), std::nullopt);
  SetMenuItem(CommandId::kSaveDiagnostics, on.enabled(LogCommand::kSaveDiagnostics), std::nullopt);
  if (log_window_) {
    log_window_->SetCopyEnabled(on.enabled(LogCommand::kCopyLog));
  }
  if (marker_changed) {
    if (!state.new_warnings && GetFocus() == new_warnings_) {
      static_cast<void>(SetFocus(tabs_));  // The focus moves on, so Tab keeps working.
    }
    static_cast<void>(ShowWindow(new_warnings_, state.new_warnings ? SW_SHOW : SW_HIDE));
    Layout();
  }
  UpdateCounts();
}

void MainWindow::OpenLogWindow() {
  Defer(L"open Show Log", [this] {
    if (!Accepting()) {
      return;
    }
    if (log_window_ && log_window_->hwnd() != nullptr) {
      log_window_->Raise();
      return;
    }
    log_window_ = std::make_unique<TextWindow>(
        context_.dialogs,
        TextWindow::Callbacks{
            .copy = [this] { static_cast<void>(CopyText(hwnd(), log_window_->text())); },
            .closed =
                [this] {
                  if (log_ != nullptr) {
                    log_->LogWindowClosed();
                  }
                  Defer(L"release Show Log", [this] { log_window_.reset(); });
                }});
    if (!log_window_->Open(hwnd(), Text(IDS_LOG_TITLE), kLogSize, false, true)) {
      log_window_.reset();
      return;
    }
    log_window_->SetCopyEnabled(log_state_.enablement.enabled(controllers::LogCommand::kCopyLog));
  });
}

void MainWindow::ShowLogLines(const services::LogLines& lines) {
  // The window opens from a deferred task: the lines wait for it.
  Defer(L"Show Log lines", [this, lines] {
    if (!log_window_ || !lines) {
      return;
    }
    std::wstring text;
    for (const std::wstring& line : *lines) {
      text.append(line).append(L"\r\n");
    }
    log_window_->SetText(text);
  });
}

void MainWindow::ShowAboutState(const controllers::AboutState& state) {
  about_state_ = state;
  SetMenuItem(CommandId::kAbout, state.enablement.enabled(controllers::AboutCommand::kAbout),
              std::nullopt);
  if (about_) {
    about_->SetCopyEnabled(state.enablement.enabled(controllers::AboutCommand::kCopyDetails));
  }
  UpdateCounts();
}

void MainWindow::OpenAbout() {
  Defer(L"open About", [this] {
    if (!Accepting()) {
      return;  // Quit stopped the controller.
    }
    about_ = std::make_unique<AboutDialog>(
        context_.dialogs, context_.common_controls,
        AboutDialog::Callbacks{.open_link =
                                   [this] {
                                     if (about_controller_ != nullptr) {
                                       about_controller_->OpenLink();
                                     }
                                   },
                               .closed =
                                   [this] {
                                     if (about_controller_ != nullptr) {
                                       about_controller_->Closed();
                                     }
                                     Defer(L"release About", [this] { about_.reset(); });
                                   }});
    // Owned by the innermost modal over the window the command came from.
    const HWND owner = context_.dialogs.modals->Owner(hwnd());
    if (!about_->Open(owner, Text(IDS_ABOUT_DIALOG_TITLE), kAboutSize, true, false)) {
      about_.reset();
      if (about_controller_ != nullptr) {
        about_controller_->Closed();
      }
      return;
    }
    about_->SetCopyEnabled(
        about_state_.enablement.enabled(controllers::AboutCommand::kCopyDetails));
  });
}

void MainWindow::ShowAboutFacts(const services::AboutLines& lines) {
  Defer(L"About facts", [this, lines] {
    if (about_ && lines) {
      about_->ShowFacts(*lines);
    }
  });
}

void MainWindow::Defer(TaskName name, std::function<void()> task) {
  context_.dialogs.dispatcher->Defer(name,
                                     [alive = std::weak_ptr<int>(alive_), run = std::move(task)] {
                                       if (!alive.expired()) {
                                         run();
                                       }
                                     });
}

}  // namespace qi::ui
