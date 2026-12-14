#include "qi/ui/processes_page.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using snapshot::ArrangedRow;
using snapshot::ProcessColumn;
using snapshot::ProcessLayout;
using snapshot::ProcessRow;
using snapshot::SortDirection;

constexpr const wchar_t* kPageClass = L"QInternalsPage";
constexpr int kFilterId = 100;
constexpr int kClearId = 101;
constexpr int kListId = 102;
constexpr unsigned kLowWordMask = 0xFFFF;
constexpr unsigned kHighWordShift = 16;
// The filter row's fixed widths, in text heights.
constexpr int kClearWidth = 4;
constexpr int kCountWidth = 8;
constexpr int kLowerPercent = 40;  // The lower pane's share of the height under the filter row.
constexpr int kPercent = 100;
constexpr int kShowHandlesId = 1;  // The Process context menu's item.

[[nodiscard]] HMENU ControlId(int id) noexcept {
  return std::bit_cast<HMENU>(static_cast<std::intptr_t>(id));
}

}  // namespace

ProcessesPage::ProcessesPage(const DialogContext& context, workers::Workers& workers,
                             snapshot::ColumnLayout columns,
                             std::function<void(const controllers::ProcessesState&)> state_changed)
    : Window(*context.dispatcher),
      context_(context),
      state_changed_(std::move(state_changed)),
      words_(CellWords::Load()),
      icons_(workers, *context.dispatcher,
             [this] { static_cast<void>(InvalidateRect(list_, nullptr, FALSE)); }) {
  state_.columns = std::move(columns);
}

ProcessesPage::~ProcessesPage() {
  Close();
  names_.reset();  // While the annotated controls exist.
  if (hwnd() != nullptr) {
    static_cast<void>(DestroyWindow(hwnd()));
  }
}

bool ProcessesPage::Create(HWND parent) {
  if (!Window::Create(kPageClass, WS_EX_CONTROLPARENT, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                      L"", parent, RECT{})) {
    return false;
  }
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  label_ = CreateWindowExW(0, L"STATIC", Text(IDS_FILTER_LABEL).c_str(),
                           WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE, 0, 0, 0, 0, hwnd(),
                           nullptr, instance, nullptr);
  // A client edge: Theme paints it in the palette's line color under Dark.
  filter_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL, 0, 0, 0,
                            0, hwnd(), ControlId(kFilterId), instance, nullptr);
  const std::wstring cue = Text(IDS_FILTER_CUE);
  static_cast<void>(
      SendMessageW(filter_, EM_SETCUEBANNER, TRUE, std::bit_cast<LPARAM>(cue.c_str())));
  clear_ = CreateWindowExW(0, L"BUTTON", Text(IDS_FILTER_CLEAR).c_str(),
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd(),
                           ControlId(kClearId), instance, nullptr);
  count_ = CreateWindowExW(0, L"STATIC", L"",
                           WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE, 0, 0, 0,
                           0, hwnd(), nullptr, instance, nullptr);
  CreateList();
  return filter_ != nullptr && list_ != nullptr;
}

void ProcessesPage::NameControls() {
  if (names_ || hwnd() == nullptr) {
    return;
  }
  names_ = std::make_unique<AccessibleNames>();
  names_->Name(filter_, Text(IDS_FILTER_NAME));
  names_->Name(list_, Text(IDS_PROCESS_LIST_NAME));
  names_->DescribeRows(list_, [this](int row) { return DescribeRow(row); });
}

void ProcessesPage::CreateList() {
  list_ =
      CreateWindowExW(0, WC_LISTVIEWW, L"",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                          LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
                      0, 0, 0, 0, hwnd(), ControlId(kListId), GetModuleHandleW(nullptr), nullptr);
  if (list_ == nullptr) {
    return;
  }
  static_cast<void>(ListView_SetExtendedListViewStyle(
      list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP));
  // The page gives each row's state image (LVIF_STATE), as a virtual list asks for nothing else.
  static_cast<void>(ListView_SetCallbackMask(list_, LVIS_STATEIMAGEMASK));
}

void ProcessesPage::SetMetrics(const Metrics& metrics) {
  dpi_ = metrics.dpi;
  columns_.Apply(list_, state_.columns, dpi_);
  text_ = metrics.text;
  gap_ = metrics.gap;
  row_ = metrics.row;
  if (metrics.icon != icons_.side()) {
    const wil::unique_himagelist old = icons_.Reset(metrics.icon, program_icon_);
    // The list keeps no share of it: LVS_SHAREIMAGELISTS.
    static_cast<void>(ListView_SetImageList(list_, icons_.images(), LVSIL_SMALL));
  }
  Layout();
  RequestIcons();
}

void ProcessesPage::SetProgramIcon(HICON icon) {
  program_icon_ = icon;
  icons_.SetGeneric(icon);
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
}

void ProcessesPage::SetStateImages(HIMAGELIST images) {
  static_cast<void>(ListView_SetImageList(list_, images, LVSIL_STATE));
}

void ProcessesPage::Close() noexcept {
  controller_ = nullptr;
  icons_.Close();
}

void ProcessesPage::SetLowerPane(HWND pane, bool shown) {
  if (pane == lower_ && shown == lower_shown_) {
    return;
  }
  lower_ = pane;
  lower_shown_ = shown;
  if (!shown && IsChild(lower_, GetFocus()) != FALSE) {
    static_cast<void>(SetFocus(list_));  // The focus moves on, so Tab keeps working.
  }
  if (lower_ != nullptr) {
    static_cast<void>(ShowWindow(lower_, shown ? SW_SHOWNA : SW_HIDE));
  }
  Layout();
}

void ProcessesPage::Layout() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int width = client.right - client.left;
  if (width == 0) {
    return;  // Not laid out yet: the window's size comes with WM_SIZE.
  }
  const int top = gap_;
  const std::wstring label = Text(IDS_FILTER_LABEL);
  SIZE size{};
  {
    const wil::unique_hdc_window dc = wil::GetDC(label_);
    if (dc) {
      const auto font = std::bit_cast<HFONT>(SendMessageW(label_, WM_GETFONT, 0, 0));
      const auto selected = wil::SelectObject(dc.get(), font);
      static_cast<void>(
          GetTextExtentPoint32W(dc.get(), label.c_str(), static_cast<int>(label.size()), &size));
    }
  }
  const int clear = text_ * kClearWidth;
  const int count = text_ * kCountWidth;
  int left = gap_;
  static_cast<void>(MoveWindow(label_, left, top, size.cx, row_, TRUE));
  left += size.cx + gap_;
  const int edit = std::max(0, width - left - (3 * gap_) - clear - count);
  static_cast<void>(MoveWindow(filter_, left, top, edit, row_, TRUE));
  left += edit + gap_;
  static_cast<void>(MoveWindow(clear_, left, top, clear, row_, TRUE));
  left += clear + gap_;
  static_cast<void>(MoveWindow(count_, left, top, count, row_, TRUE));
  const int list_top = top + row_ + gap_;
  const int below = std::max(0, static_cast<int>(client.bottom) - list_top);
  // The pane's share is kept before the pane is made, so the list keeps its height.
  const int lower = lower_shown_ ? below * kLowerPercent / kPercent : 0;
  static_cast<void>(MoveWindow(list_, 0, list_top, width, std::max(0, below - lower), TRUE));
  if (lower > 0 && lower_ != nullptr) {
    static_cast<void>(MoveWindow(lower_, 0, list_top + below - lower + gap_, width,
                                 std::max(0, lower - gap_), TRUE));
  }
}

void ProcessesPage::OnContextMenu(POINT screen) {
  if (controller_ == nullptr) {
    return;
  }
  const int index = ContextMenuRow(list_, screen);  // Selects the row: the selection follows.
  if (ProcessAt(index) == nullptr) {
    return;
  }
  const wil::unique_hmenu menu(CreatePopupMenu());
  if (!menu) {
    return;
  }
  const bool enabled = state_.enablement.enabled(controllers::ProcessCommand::kLowerPane);
  static_cast<void>(AppendMenuW(menu.get(), MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED),
                                kShowHandlesId, Text(IDS_MENU_SHOW_HANDLES).c_str()));
  if (TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd(),
                       nullptr) == kShowHandlesId &&
      controller_ != nullptr) {
    const UiTask timed(*context_.dispatcher, L"Show Handles");  // The command, not the menu.
    controller_->ShowLowerPane();
  }
}

void ProcessesPage::ShowRows(const std::shared_ptr<const snapshot::ArrangedRows>& rows) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  const UiSpan shown(dispatcher, L"ShowRows");
  const bool filtered = rows && rows->filter != (rows_ ? rows_->filter : std::wstring());
  rows_ = rows;
  const std::size_t matches = rows_ ? rows_->matches : 0;
  {
    const UiSpan step(dispatcher, L"ShowRows count text");
    const std::wstring count =
        Format(matches == 1 ? IDS_PROCESS_COUNT_ONE : IDS_PROCESS_COUNT, matches);
    static_cast<void>(SetWindowTextW(count_, count.c_str()));
  }
  const int count = rows_ ? static_cast<int>(rows_->rows.size()) : 0;
  // Sent only for a new count: the message can wait hundreds of ms for the GPU.
  if (count != ListView_GetItemCount(list_)) {
    const UiSpan step(dispatcher, L"ShowRows LVM_SETITEMCOUNT");
    // The list keeps its selected index across a count change, which then names another row.
    syncing_ = true;
    const auto synced = wil::scope_exit([this]() noexcept { syncing_ = false; });
    static_cast<void>(SendMessageW(list_, LVM_SETITEMCOUNT, static_cast<WPARAM>(count),
                                   LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL));
  }
  {
    const UiSpan step(dispatcher, L"ShowRows SyncSelection");
    SyncSelection();
  }
  if (filtered && !rows_->rows.empty()) {
    const UiSpan step(dispatcher, L"ShowRows EnsureVisible");
    // Another filter: from the top, or at the selected row when it still shows.
    static_cast<void>(ListView_EnsureVisible(
        list_, std::max(ListView_GetNextItem(list_, -1, LVNI_SELECTED), 0), FALSE));
  }
  {
    const UiSpan step(dispatcher, L"ShowRows InvalidateRect");
    static_cast<void>(InvalidateRect(list_, nullptr, TRUE));
  }
  const UiSpan step(dispatcher, L"ShowRows RequestIcons");
  RequestIcons();
}

void ProcessesPage::ShowState(const controllers::ProcessesState& state) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  const UiSpan shown(dispatcher, L"ProcessesPage::ShowState");
  const bool order_changed = state.order != state_.order;
  const bool selection_changed = state.selection != state_.selection;
  const bool columns_changed = state.columns != state_.columns;
  state_ = state;
  if (columns_changed) {
    const UiSpan step(dispatcher, L"ProcessesPage::ShowState columns");
    columns_.Apply(list_, state_.columns, dpi_);
  }
  if (order_changed || columns_changed) {
    const UiSpan step(dispatcher, L"ProcessesPage::ShowState sort arrow");
    ShowSortArrow();
  }
  if (selection_changed) {
    const UiSpan step(dispatcher, L"ProcessesPage::ShowState SyncSelection");
    SyncSelection();
  }
  if (state_changed_) {
    const UiSpan step(dispatcher, L"ProcessesPage state_changed_");
    state_changed_(state_);
  }
}

void ProcessesPage::SyncSelection() {
  int selected = -1;
  if (state_.selection && rows_ && rows_->processes) {
    const auto found = std::ranges::find_if(rows_->rows, [this](const ArrangedRow& row) {
      return rows_->Process(row).key == *state_.selection;
    });
    if (found != rows_->rows.end()) {
      selected = static_cast<int>(found - rows_->rows.begin());
    }
  }
  if (selected == ListView_GetNextItem(list_, -1, LVNI_SELECTED)) {
    return;
  }
  syncing_ = true;
  const auto synced = wil::scope_exit([this]() noexcept { syncing_ = false; });
  constexpr UINT kState = LVIS_SELECTED | LVIS_FOCUSED;
  ListView_SetItemState(list_, -1, 0, kState);
  if (selected >= 0) {
    ListView_SetItemState(list_, selected, kState, kState);
  }
}

void ProcessesPage::OnSelected() {
  if (syncing_ || controller_ == nullptr) {
    return;
  }
  const ProcessRow* process = ProcessAt(ListView_GetNextItem(list_, -1, LVNI_SELECTED));
  controller_->Select(process != nullptr ? std::optional<ProcessKey>(process->key) : std::nullopt);
}

void ProcessesPage::ShowSortArrow() {
  const HWND header = ListView_GetHeader(list_);
  for (int i = 0; i < columns_.count(); ++i) {
    HDITEMW item{};
    item.mask = HDI_FORMAT;
    static_cast<void>(Header_GetItem(header, i, &item));
    const int shown = item.fmt;
    item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
    if (state_.order.layout == ProcessLayout::kFlat && columns_.At(i) == state_.order.column) {
      item.fmt |= state_.order.direction == SortDirection::kAscending ? HDF_SORTUP : HDF_SORTDOWN;
    }
    if (item.fmt != shown) {
      static_cast<void>(Header_SetItem(header, i, &item));
    }
  }
}

void ProcessesPage::SendColumns() {
  context_.dispatcher->Defer(L"list columns", [this, alive = std::weak_ptr<int>(alive_)] {
    if (!alive.expired() && controller_ != nullptr) {
      controller_->SetColumns(columns_.Read(list_));
    }
  });
}

void ProcessesPage::RequestIcons() {
  if (icons_queued_) {
    return;
  }
  context_.dispatcher->Defer(L"visible icons", [this, alive = std::weak_ptr<int>(alive_)] {
    if (alive.expired()) {
      return;
    }
    icons_queued_ = false;
    const int top = ListView_GetTopIndex(list_);
    const int shown = ListView_GetCountPerPage(list_) + 1;  // A row cut off at the bottom too.
    std::vector<std::wstring> paths;
    for (int i = top; i < top + shown; ++i) {
      const ProcessRow* process = ProcessAt(i);
      if (process != nullptr && process->image_path && *process->image_path) {
        paths.push_back(**process->image_path);
      }
    }
    icons_.Show(paths);
  });
  icons_queued_ = true;
}

LRESULT ProcessesPage::OnListNotify(LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  switch (header.code) {
    // The list asks these while it paints: each is a lookup, part of the paint's time.
    case LVN_GETDISPINFOW:
      OnDisplayInfo(std::bit_cast<NMLVDISPINFOW*>(lparam)->item);
      return 0;
    case NM_CUSTOMDRAW:
      return OnCustomDraw(*std::bit_cast<NMLVCUSTOMDRAW*>(lparam));
    case LVN_ODCACHEHINT:
      RequestIcons();  // Sent before a paint with other rows on screen.
      return 0;
    case LVN_ODFINDITEMW: {
      const UiTask timed(dispatcher, L"LVN_ODFINDITEM");
      const auto& find = *std::bit_cast<const NMLVFINDITEMW*>(lparam);
      return (find.lvfi.flags & (LVFI_STRING | LVFI_PARTIAL)) != 0 && find.lvfi.psz != nullptr
                 ? FindRow(find.lvfi.psz, find.iStart)
                 : -1;
    }
    case LVN_ITEMCHANGED: {
      const UiTask timed(dispatcher, L"LVN_ITEMCHANGED");
      const auto& change = *std::bit_cast<const NMLISTVIEW*>(lparam);
      if ((change.uChanged & LVIF_STATE) != 0 &&
          ((change.uOldState ^ change.uNewState) & LVIS_SELECTED) != 0) {
        OnSelected();
      }
      return 0;
    }
    case LVN_COLUMNCLICK: {
      const UiTask timed(dispatcher, L"LVN_COLUMNCLICK");
      const std::optional<ProcessColumn> column =
          columns_.At(std::bit_cast<const NMLISTVIEW*>(lparam)->iSubItem);
      if (controller_ != nullptr && column) {
        controller_->SortBy(*column);
      }
      return 0;
    }
    default:
      return 0;
  }
}

void ProcessesPage::OnCommand(int id, int code) {
  if (id == kClearId && code == BN_CLICKED) {
    static_cast<void>(SetWindowTextW(filter_, L""));  // EN_CHANGE sends it on.
    static_cast<void>(SetFocus(filter_));
  } else if (id == kFilterId && code == EN_CHANGE && controller_ != nullptr) {
    const int length = GetWindowTextLengthW(filter_);
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    const int read = GetWindowTextW(filter_, text.data(), length + 1);
    text.resize(static_cast<std::size_t>(std::max(read, 0)));
    controller_->SetFilter(std::move(text));
  }
}

LRESULT ProcessesPage::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  switch (message) {
    case WM_SIZE: {
      const UiTask timed(dispatcher, L"WM_SIZE");
      if (list_ != nullptr) {  // Null while the controls are created.
        Layout();
        RequestIcons();  // More rows can be on screen.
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
