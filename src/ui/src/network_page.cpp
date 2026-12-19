#include "qi/ui/network_page.h"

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
#include <string>
#include <utility>

#include "page_controls.h"
#include "qi/controllers/network_controller.h"
#include "qi/services/network_service.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using detail::Checked;
using detail::SetChecked;
using detail::TextWidth;
using detail::WindowText;

constexpr const wchar_t* kPageClass = L"QInternalsNetworkPage";
constexpr int kFilterId = 100;
constexpr int kClearId = 101;
constexpr int kListId = 102;
constexpr int kTcpId = 103;
constexpr int kUdpId = 104;
constexpr int kListeningId = 105;
constexpr unsigned kLowWordMask = 0xFFFF;
constexpr unsigned kHighWordShift = 16;
// The filter row's fixed widths, in text heights.
constexpr int kClearWidth = 4;
constexpr int kCountWidth = 8;
constexpr int kCheckBoxWidth = 2;  // A check box's box and margin beside its text.
constexpr int kLeastEdit = 10;     // The filter edit keeps this much before the row is cut.

[[nodiscard]] HMENU ControlId(int id) noexcept {
  return std::bit_cast<HMENU>(static_cast<std::intptr_t>(id));
}

}  // namespace

NetworkPage::NetworkPage(const DialogContext& context, workers::Workers& workers,
                         std::function<void(const controllers::NetworkState&)> state_changed)
    : Window(*context.dispatcher),
      context_(context),
      state_changed_(std::move(state_changed)),
      words_(NetworkCellWords::Load()),
      icons_(workers, *context.dispatcher, [] {}) {}

NetworkPage::~NetworkPage() {
  Close();
  names_.reset();  // While the annotated controls exist.
  if (hwnd() != nullptr) {
    static_cast<void>(DestroyWindow(hwnd()));
  }
}

bool NetworkPage::Create(HWND parent, HFONT font) {
  if (!Window::Create(kPageClass, WS_EX_CONTROLPARENT, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                      L"", parent, RECT{})) {
    return false;
  }
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  const auto control = [this, instance](DWORD ex_style, const wchar_t* type,
                                        const std::wstring& text, DWORD style, int id) {
    return CreateWindowExW(ex_style, type, text.c_str(), WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                           hwnd(), id < 0 ? nullptr : ControlId(id), instance, nullptr);
  };
  label_ = control(0, L"STATIC", Text(IDS_FILTER_LABEL), SS_LEFT | SS_CENTERIMAGE, -1);
  // A client edge: Theme paints it in the palette's line color under Dark.
  filter_ =
      control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL, kFilterId);
  const std::wstring cue = Text(IDS_ENDPOINT_FILTER_CUE);
  static_cast<void>(
      SendMessageW(filter_, EM_SETCUEBANNER, TRUE, std::bit_cast<LPARAM>(cue.c_str())));
  clear_ = control(0, L"BUTTON", Text(IDS_FILTER_CLEAR), WS_TABSTOP | BS_PUSHBUTTON, kClearId);
  tcp_ = control(0, L"BUTTON", Text(IDS_ENDPOINT_TCP), WS_TABSTOP | BS_AUTOCHECKBOX, kTcpId);
  udp_ = control(0, L"BUTTON", Text(IDS_ENDPOINT_UDP), WS_TABSTOP | BS_AUTOCHECKBOX, kUdpId);
  listening_ = control(0, L"BUTTON", Text(IDS_ENDPOINT_LISTENING), WS_TABSTOP | BS_AUTOCHECKBOX,
                       kListeningId);
  count_ = control(0, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE, -1);
  for (const HWND box : {tcp_, udp_, listening_}) {
    SetChecked(box, true);  // The filter's defaults.
  }
  CreateList();
  SetChildFonts(hwnd(), font);
  return filter_ != nullptr && list_ != nullptr;
}

void NetworkPage::CreateList() {
  list_ =
      CreateWindowExW(0, WC_LISTVIEWW, L"",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                          LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
                      0, 0, 0, 0, hwnd(), ControlId(kListId), GetModuleHandleW(nullptr), nullptr);
  if (list_ != nullptr) {
    static_cast<void>(ListView_SetExtendedListViewStyle(
        list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP));
  }
}

void NetworkPage::NameControls() {
  if (names_ || hwnd() == nullptr) {
    return;
  }
  names_ = std::make_unique<AccessibleNames>();
  names_->Name(filter_, Text(IDS_ENDPOINT_FILTER_NAME));
  names_->Name(list_, Text(IDS_ENDPOINT_LIST_NAME));
  names_->DescribeRows(list_, [this](int row) { return DescribeRow(row); });
}

void NetworkPage::SetMetrics(const Metrics& metrics) {
  dpi_ = metrics.dpi;
  columns_.Apply(list_, state_.columns, dpi_);
  ShowSortArrow();
  text_ = metrics.text;
  gap_ = metrics.gap;
  row_ = metrics.row;
  if (metrics.icon != icons_.side()) {
    const wil::unique_himagelist old = icons_.Reset(metrics.icon, program_icon_);
    // The list keeps no share of it: LVS_SHAREIMAGELISTS.
    static_cast<void>(ListView_SetImageList(list_, icons_.images(), LVSIL_SMALL));
  }
  Layout();
  RequestOnScreen();
}

void NetworkPage::SetProgramIcon(HICON icon) {
  program_icon_ = icon;
  icons_.SetGeneric(icon);
  if (list_ != nullptr) {  // InvalidateRect of null repaints every window.
    static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  }
}

void NetworkPage::Close() noexcept {
  controller_ = nullptr;
  icons_.Close();
}

void NetworkPage::Layout() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int width = client.right - client.left;
  if (width == 0) {
    return;  // Not laid out yet: the window's size comes with WM_SIZE.
  }
  const int top = gap_;
  const int label = TextWidth(label_);
  const int boxes =
      TextWidth(tcp_) + TextWidth(udp_) + TextWidth(listening_) + (3 * text_ * kCheckBoxWidth);
  const int clear = text_ * kClearWidth;
  const int count = text_ * kCountWidth;
  const int edit = std::max(text_ * kLeastEdit, width - label - boxes - clear - count - (7 * gap_));
  int left = gap_;
  const auto place = [&left, top, this](HWND control, int control_width) {
    static_cast<void>(MoveWindow(control, left, top, control_width, row_, TRUE));
    left += control_width + gap_;
  };
  place(label_, label);
  place(filter_, edit);
  place(clear_, clear);
  place(tcp_, TextWidth(tcp_) + (text_ * kCheckBoxWidth));
  place(udp_, TextWidth(udp_) + (text_ * kCheckBoxWidth));
  place(listening_, TextWidth(listening_) + (text_ * kCheckBoxWidth));
  place(count_, count);
  const int list_top = top + row_ + gap_;
  static_cast<void>(MoveWindow(list_, 0, list_top, width,
                               std::max(0, static_cast<int>(client.bottom) - list_top), TRUE));
}

void NetworkPage::ShowRows(const std::shared_ptr<const services::NetworkRows>& rows) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  const UiSpan shown(dispatcher, L"NetworkPage::ShowRows");
  if (list_ == nullptr) {
    rows_ = rows;  // Not made yet: the first ShowRows after Create lists them.
    return;
  }
  const services::ShownEndpoint* selected = RowAt(ListView_GetNextItem(list_, -1, LVNI_SELECTED));
  const std::optional<snapshot::EndpointId> kept =
      selected != nullptr ? std::optional(snapshot::IdOf(selected->row)) : std::nullopt;
  rows_ = rows;
  const std::size_t shown_rows = rows_ ? rows_->rows.size() : 0;
  detail::SetText(count_, shown_rows == 1 ? Text(IDS_ENDPOINT_COUNT_ONE)
                                          : Format(IDS_ENDPOINT_COUNT, shown_rows));
  const int count = static_cast<int>(shown_rows);
  // Sent only for a new count: the message can wait hundreds of ms for the GPU.
  if (count != ListView_GetItemCount(list_)) {
    const UiSpan step(dispatcher, L"NetworkPage LVM_SETITEMCOUNT");
    static_cast<void>(SendMessageW(list_, LVM_SETITEMCOUNT, static_cast<WPARAM>(count),
                                   LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL));
  }
  Reselect(kept);
  static_cast<void>(InvalidateRect(list_, nullptr, TRUE));
  RequestOnScreen();
}

void NetworkPage::ShowNames(const std::shared_ptr<const services::AddressNameMap>& names) {
  names_seen_ = names;
  if (list_ != nullptr) {  // InvalidateRect of null repaints every window.
    static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  }
}

void NetworkPage::ShowCounters(
    const std::shared_ptr<const services::NetworkCounterTable>& counters) {
  counters_ = counters;
  if (list_ != nullptr) {  // InvalidateRect of null repaints every window.
    static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  }
}

void NetworkPage::ShowState(const controllers::NetworkState& state) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  const UiSpan shown(dispatcher, L"NetworkPage::ShowState");
  const bool columns_changed = state.columns != state_.columns;
  const bool order_changed = state.order != state_.order;
  const bool cells_changed =
      state.resolve != state_.resolve || state.counters.status != state_.counters.status;
  state_ = state;
  if (list_ == nullptr) {
    if (state_changed_) {
      state_changed_(state_);  // Not made yet: SetMetrics gives the list its columns.
    }
    return;
  }
  if (columns_changed) {
    columns_.Apply(list_, state_.columns, dpi_);
  }
  if (columns_changed || order_changed) {
    ShowSortArrow();
  }
  if (cells_changed) {
    static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  }
  const bool filtering = state_.enablement.enabled(controllers::NetworkCommand::kFilter);
  for (const HWND control : {filter_, clear_, tcp_, udp_, listening_}) {
    if ((IsWindowEnabled(control) != FALSE) != filtering) {
      if (!filtering && GetFocus() == control) {
        static_cast<void>(SetFocus(list_));  // The focus moves on, so Tab keeps working.
      }
      static_cast<void>(EnableWindow(control, filtering ? TRUE : FALSE));
    }
  }
  if (state_changed_) {
    state_changed_(state_);
  }
}

void NetworkPage::ShowSortArrow() {
  const int subitem = state_.order ? columns_.IndexOf(state_.order->column) : -1;
  ui::ShowSortArrow(list_, {.subitem = subitem,
                            .descending = state_.order.has_value() && state_.order->descending});
}

void NetworkPage::SendFilter() {
  if (controller_ == nullptr) {
    return;
  }
  services::NetworkFilter filter = state_.filter;
  filter.text = WindowText(filter_);
  filter.tcp = Checked(tcp_);
  filter.udp = Checked(udp_);
  filter.listening = Checked(listening_);
  controller_->SetFilter(std::move(filter));
}

void NetworkPage::SendColumns() {
  context_.dispatcher->Defer(L"network columns", [this, alive = std::weak_ptr<int>(alive_)] {
    if (!alive.expired() && controller_ != nullptr) {
      controller_->SetColumns(columns_.Read(list_));
    }
  });
}

void NetworkPage::OnCommand(int id, int code) {
  if (id == kClearId && code == BN_CLICKED) {
    static_cast<void>(SetWindowTextW(filter_, L""));  // EN_CHANGE sends it on.
    static_cast<void>(SetFocus(filter_));
  } else if ((id == kFilterId && code == EN_CHANGE) ||
             ((id == kTcpId || id == kUdpId || id == kListeningId) && code == BN_CLICKED)) {
    SendFilter();
  }
}

LRESULT NetworkPage::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  switch (message) {
    case WM_SIZE: {
      const UiTask timed(dispatcher, L"WM_SIZE");
      if (list_ != nullptr) {  // Null while the controls are created.
        Layout();
        RequestOnScreen();  // More rows can be on screen.
      }
      return 0;
    }
    case WM_COMMAND: {
      const UiTask timed(dispatcher, L"WM_COMMAND");
      OnCommand(static_cast<int>(wparam & kLowWordMask),
                static_cast<int>((wparam >> kHighWordShift) & kLowWordMask));
      return 0;
    }
    case WM_NOTIFY: {
      const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
      if (list_ == nullptr) {
        break;
      }
      if (header.hwndFrom == list_) {
        return OnListNotify(lparam);
      }
      // The list passes its header's notices on. Read by code alone, so either text form counts.
      if (header.code == HDN_ENDDRAG || header.code == HDN_ENDTRACKW ||
          header.code == HDN_ENDTRACKA || header.code == HDN_DIVIDERDBLCLICKW ||
          header.code == HDN_DIVIDERDBLCLICKA) {
        SendColumns();
        return 0;  // Lets a drag drop the column.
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
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN: {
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
