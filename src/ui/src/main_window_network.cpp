// The main window's part of the Network tab: making its page and status part, its commands from
// the menu and the shortcuts, what the menus and the status row show of its state, and the
// Processes tab's Pause Updates and Update Interval forwarded to it. The page is NetworkPage.

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <optional>
#include <string>

#include "main_window_parts.h"
#include "page_controls.h"
#include "qi/common/log_sink.h"
#include "qi/controllers/network_controller.h"
#include "qi/controllers/processes_controller.h"
#include "qi/services/network_counters.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/ui/icons.h"
#include "qi/ui/main_window.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using controllers::NetworkCommand;
using detail::Id;
using services::CounterStatus;

// The counters' state as the status part words it; empty while there is none to show.
[[nodiscard]] std::wstring CountersText(const controllers::CounterState& counters) {
  switch (counters.status) {
    case CounterStatus::kCounting:
      return Format(IDS_ENDPOINT_COUNTERS_SINCE, TimeOfDayText(counters.since));
    case CounterStatus::kAdministrator:
      return Format(IDS_ENDPOINT_COUNTERS, Text(IDS_ENDPOINT_ADMINISTRATOR));
    case CounterStatus::kUnavailable:
      return Format(IDS_ENDPOINT_COUNTERS, Text(IDS_ENDPOINT_UNAVAILABLE));
    case CounterStatus::kOff:
    case CounterStatus::kStarting:
      break;
  }
  return {};
}

}  // namespace

HWND MainWindow::CreateNetworkPage() {
  const UiTask timed(*context_.dialogs.dispatcher, L"create Network page");
  if (!network_page_.Create(hwnd(), metrics_.font.get())) {
    context_.dialogs.dispatcher->log().Write(LogLevel::kWarn, L"ui",
                                             L"the Network page was not made: its tab stays empty");
    return nullptr;
  }
  // SS_NOTIFY: without it a static control passes the pointer's messages on, and its tooltip would
  // see none.
  network_status_ = CreateWindowExW(
      0, L"STATIC", L"",
      WS_CHILD | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS | SS_CENTERIMAGE | SS_NOTIFY, 0, 0, 0, 0,
      hwnd(), nullptr, GetModuleHandleW(nullptr), nullptr);
  static_cast<void>(
      SendMessageW(network_status_, WM_SETFONT, std::bit_cast<WPARAM>(metrics_.font.get()), FALSE));
  // First: SetMetrics builds the image list with it.
  network_page_.SetProgramIcon(icons_->Icon(UiIcon::kProgram, context_.dialogs.theme->dark()));
  network_page_.SetMetrics(metrics_);
  context_.dialogs.theme->ApplyChildren(network_page_.hwnd());
  PlacePage(network_page_.hwnd());  // Last: its size lays it out, once.
  if (network_ != nullptr) {
    network_page_.ShowState(network_->state());
  }
  Defer(L"network page names", [this] { network_page_.NameControls(); });
  return network_page_.hwnd();
}

bool MainWindow::OnNetworkCommand(CommandId id) {
  if (network_ == nullptr) {
    return false;
  }
  const bool selected = tab_ == kNetworkTab;
  switch (id) {
    case CommandId::kResolveAddresses:
      network_->SetResolve(!network_state_.resolve);
      return true;
    case CommandId::kRefreshNow:
      if (selected) {
        network_->RefreshNow();
      }
      return selected;
    case CommandId::kColumns:
      if (selected && network_state_.enablement.enabled(NetworkCommand::kColumns)) {
        Defer(L"open dialog", [this] {
          if (Accepting() && network_ != nullptr) {
            dialogs_.OpenNetworkColumns(*network_);
          }
        });
      }
      return selected;
    case CommandId::kSaveColumnSet:
    case CommandId::kOrganizeColumnSets:
      return selected && !network_state_.enablement.enabled(NetworkCommand::kColumnSets);
    default:
      // A saved set: dropped on this tab, where its item is disabled.
      return id >= CommandId::kColumnSet1 && selected &&
             !network_state_.enablement.enabled(NetworkCommand::kColumnSets);
  }
}

void MainWindow::ShowNetworkState(const controllers::NetworkState& state) {
  const bool menus_changed =
      state.resolve != network_state_.resolve || state.enablement != network_state_.enablement;
  network_state_ = state;
  if (menus_changed) {
    SetMenuItem(CommandId::kResolveAddresses, state.enablement.enabled(NetworkCommand::kResolve),
                state.resolve);
    ShowTabMenus();
  }
  ShowNetworkStatus();
  UpdateCounts();
}

void MainWindow::ShowTabMenus() {
  using controllers::ProcessCommand;
  const bool network = tab_ == kNetworkTab && network_ != nullptr;
  const auto& processes = processes_state_.enablement;
  const auto& endpoints = network_state_.enablement;
  SetMenuItem(CommandId::kRefreshNow,
              network ? endpoints.enabled(NetworkCommand::kRefreshNow)
                      : processes.enabled(ProcessCommand::kRefreshNow),
              std::nullopt);
  SetMenuItem(CommandId::kColumns,
              network ? endpoints.enabled(NetworkCommand::kColumns)
                      : processes.enabled(ProcessCommand::kColumns),
              std::nullopt);
  const bool sets = network ? endpoints.enabled(NetworkCommand::kColumnSets)
                            : processes.enabled(ProcessCommand::kColumnSets);
  SetMenuItem(CommandId::kSaveColumnSet, sets, std::nullopt);
  SetMenuItem(CommandId::kOrganizeColumnSets, sets, std::nullopt);
  for (std::size_t i = 0; i < processes_state_.column_sets.size(); ++i) {
    // Not in kMenuItems: no icon, so the state alone.
    static_cast<void>(
        EnableMenuItem(menu_, static_cast<UINT>(Id(CommandId::kColumnSet1) + i),
                       static_cast<UINT>(MF_BYCOMMAND | (sets ? MF_ENABLED : MF_GRAYED))));
  }
}

void MainWindow::ShowNetworkStatus() {
  if (network_status_ == nullptr) {
    return;  // Made with the page.
  }
  std::wstring text = Format(IDS_ENDPOINT_STATUS, network_state_.endpoints, network_state_.added,
                             network_state_.changed, network_state_.closed);
  for (const std::wstring& part :
       {CountersText(network_state_.counters),
        network_state_.counters.events_lost > 0
            ? Format(IDS_ENDPOINT_LOST, network_state_.counters.events_lost)
            : std::wstring()}) {
    if (!part.empty()) {
      text.append(L"  ").append(part);
    }
  }
  const int before = NetworkStatusWidth();
  detail::SetText(network_status_, text);
  std::wstring unread;
  for (const snapshot::FamilyFailure& failure : network_state_.failures) {
    unread.append(unread.empty() ? L"" : L"; ")
        .append(Format(IDS_ENDPOINT_TABLE_TIP,
                       Text(IDS_ENDPOINT_TCP + static_cast<int>(failure.family)),
                       failure.error.ToString()));
  }
  if (network_status_tip_ != nullptr || !unread.empty()) {
    ShowPartTip(network_status_tip_, network_status_, std::move(unread));
  }
  const bool shown = tab_ == kNetworkTab;
  if (((GetWindowLongPtrW(network_status_, GWL_STYLE) & WS_VISIBLE) != 0) != shown) {
    static_cast<void>(ShowWindow(network_status_, shown ? SW_SHOWNA : SW_HIDE));
    LayoutStatusRow();
  } else if (shown && NetworkStatusWidth() != before) {
    LayoutStatusRow();  // The part widens and narrows with its text, a step at a time.
  }
}

int MainWindow::NetworkStatusWidth() const {
  const int step = std::max(1, metrics_.text * 4);
  return (detail::TextWidth(network_status_) + step - 1) / step * step;
}

void MainWindow::ForwardUpdates() {
  if (network_ != nullptr) {
    network_->SetUpdates(processes_state_.updates);
    network_->SetInterval(processes_state_.interval);
  }
}

}  // namespace qi::ui
