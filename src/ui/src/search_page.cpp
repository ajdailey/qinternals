#include "qi/ui/search_page.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "page_controls.h"
#include "qi/controllers/handles_controller.h"
#include "qi/ui/icons.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"
#include "qi/ui/window_moves.h"

namespace qi::ui {
namespace {

using detail::Checked;
using detail::kPercent;
using detail::WindowText;

constexpr int kFindId = 200;
constexpr int kRegexId = 201;
constexpr int kSearchId = 202;
constexpr int kCancelId = 203;
constexpr int kRefreshId = 204;
constexpr int kAutoRefreshId = 205;
constexpr int kListId = 206;
constexpr unsigned kLowWordMask = 0xFFFF;
constexpr unsigned kHighWordShift = 16;
// Fixed widths, in text heights.
constexpr int kButtonWidth = 5;
constexpr int kToggleWidth = 2;
constexpr int kTakenWidth = 7;
constexpr int kAutoWidth = 4;
constexpr int kCountWidth = 7;
constexpr int kPatternErrorWidth = 12;  // At least.
constexpr int kProgressWidth = 12;
constexpr int kCheckBoxWidth = 2;  // A check box's box and margin beside its text.
constexpr int kDropRows = 12;      // A combo box's list, in rows.

constexpr DWORD kLabel = SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE;

// `control`'s text's width in its font.
[[nodiscard]] int TextWidth(HWND control) {
  const std::wstring text = WindowText(control);
  SIZE size{};
  const wil::unique_hdc_window dc = wil::GetDC(control);
  if (dc) {
    const auto font = std::bit_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    const auto selected = wil::SelectObject(dc.get(), font);
    static_cast<void>(
        GetTextExtentPoint32W(dc.get(), text.c_str(), static_cast<int>(text.size()), &size));
  }
  return size.cx;
}

}  // namespace

SearchPage::SearchPage(const DialogContext& context, workers::Workers& workers,
                       ProcessLookup processes, const Identity& identity)
    : Window(*context.dispatcher),
      context_(context),
      processes_(std::move(processes)),
      identity_(identity),
      icons_(workers, *context.dispatcher,
             [this] { static_cast<void>(InvalidateRect(list_, nullptr, FALSE)); }) {}

void SearchPage::Destroy() noexcept {
  CloseInput();
  names_.reset();  // While the annotated controls exist.
  if (hwnd() != nullptr) {
    static_cast<void>(DestroyWindow(hwnd()));
  }
}

void SearchPage::CloseInput() noexcept {
  closed_ = true;
  icons_.Close();
}

bool SearchPage::Create(HWND parent, HFONT font) {
  if (!Window::Create(identity_.window_class, WS_EX_CONTROLPARENT,
                      WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, L"", parent, RECT{})) {
    return false;
  }
  font_ = font;
  const auto borrowed = wil::scope_exit([this]() noexcept { font_ = nullptr; });
  CreateControls();
  list_ = CreateReportList(hwnd(), kListId);
  SetNewFont(list_);  // The list gives it to its header.
  if (find_ == nullptr || list_ == nullptr) {
    // Destroyed with its controls: hwnd() is null again, so nothing treats the page as made.
    static_cast<void>(DestroyWindow(hwnd()));
    find_ = nullptr;
    list_ = nullptr;
    return false;
  }
  // What the controller showed before the page was made.
  Render();
  SetItemCount();
  return true;
}

HWND SearchPage::MakeControl(const wchar_t* type, int text, DWORD style, int id) const {
  const DWORD edge = id == kFindId ? WS_EX_CLIENTEDGE : 0;
  const HWND control = CreateWindowExW(
      edge, type, text == 0 ? L"" : Text(text).c_str(), WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
      hwnd(), id == 0 ? nullptr : std::bit_cast<HMENU>(static_cast<std::intptr_t>(id)),
      GetModuleHandleW(nullptr), nullptr);
  SetNewFont(control);
  return control;
}

void SearchPage::SetNewFont(HWND control) const {
  static_cast<void>(SendMessageW(control, WM_SETFONT, std::bit_cast<WPARAM>(font_), FALSE));
}

void SearchPage::CreateControls() {
  find_label_ = MakeControl(L"STATIC", IDS_HANDLES_FIND_LABEL, kLabel, 0);
  find_ = MakeControl(L"EDIT", 0, WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL, kFindId);
  regex_ = MakeControl(L"BUTTON", IDS_HANDLES_REGEX, WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE,
                       kRegexId);
  filters_.clear();
  CreateFilters();
  search_ = MakeControl(L"BUTTON", IDS_HANDLES_SEARCH, WS_TABSTOP | BS_PUSHBUTTON, kSearchId);
  cancel_ = MakeControl(L"BUTTON", IDS_HANDLES_CANCEL, WS_TABSTOP | BS_PUSHBUTTON, kCancelId);
  actions_.clear();
  CreateActions();
  refresh_ = MakeControl(L"BUTTON", IDS_HANDLES_REFRESH, WS_TABSTOP | BS_PUSHBUTTON, kRefreshId);
  taken_ = MakeControl(L"STATIC", 0, kLabel, 0);
  auto_label_ = MakeControl(L"STATIC", IDS_HANDLES_AUTO_LABEL, kLabel, 0);
  auto_refresh_ =
      MakeControl(WC_COMBOBOXW, 0, WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kAutoRefreshId);
  pattern_error_ = MakeControl(L"STATIC", 0, kLabel | SS_ENDELLIPSIS, 0);
  count_ = MakeControl(L"STATIC", 0, SS_RIGHT | SS_NOPREFIX | SS_CENTERIMAGE, 0);
  status_ = MakeControl(L"STATIC", 0, kLabel | SS_ENDELLIPSIS, 0);
  progress_ = MakeControl(PROGRESS_CLASSW, 0, 0, 0);
  static_cast<void>(SendMessageW(progress_, PBM_SETRANGE32, 0, kPercent));
  std::vector<std::wstring> intervals;
  intervals.reserve(controllers::kAutoRefreshIntervals.size());
  for (const std::chrono::seconds interval : controllers::kAutoRefreshIntervals) {
    intervals.push_back(interval.count() == 0 ? Text(IDS_HANDLES_AUTO_OFF)
                                              : Format(IDS_HANDLES_AUTO_SECONDS, interval.count()));
  }
  detail::FillCombo(auto_refresh_, intervals);
  static_cast<void>(SendMessageW(auto_refresh_, CB_SETCURSEL, 0, 0));
}

void SearchPage::SetMetrics(const Metrics& metrics) {
  dpi_ = metrics.dpi;
  text_ = metrics.text;
  gap_ = metrics.gap;
  row_ = metrics.row;
  SetColumns(dpi_);
  ShowSortArrow(list_, arrow_);  // Columns made by the first call.
  if (metrics.icon != icons_.side()) {
    const wil::unique_himagelist old = icons_.Reset(metrics.icon, program_icon_, fixed_icons_);
    // The list keeps no share of it: LVS_SHAREIMAGELISTS.
    static_cast<void>(ListView_SetImageList(list_, icons_.images(), LVSIL_SMALL));
  }
  Layout();
  RequestIcons();
}

void SearchPage::SetIcons(HICON program, std::span<const HICON> fixed) {
  const bool first = fixed_icons_.empty() && !fixed.empty();
  program_icon_ = program;
  fixed_icons_.assign(fixed.begin(), fixed.end());
  if (first && icons_.side() != 0) {
    // The list SetMetrics made has no fixed icons yet: one with them in their places.
    const wil::unique_himagelist old = icons_.Reset(icons_.side(), program_icon_, fixed_icons_);
    static_cast<void>(ListView_SetImageList(list_, icons_.images(), LVSIL_SMALL));
  } else {
    icons_.SetGeneric(program);
    icons_.SetFixed(fixed_icons_);
  }
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  RequestIcons();
}

void SearchPage::NameControls() {
  if (names_ || hwnd() == nullptr) {
    return;
  }
  names_ = std::make_unique<AccessibleNames>();
  names_->Name(find_, Text(identity_.find_name));
  names_->Name(regex_, Text(IDS_HANDLES_REGEX_NAME));
  NameFilters(*names_);
  names_->Name(auto_refresh_, Text(IDS_HANDLES_AUTO_NAME));
  names_->Name(list_, Text(identity_.list_name));
  names_->Name(progress_, Text(IDS_HANDLES_PROGRESS_NAME));
  names_->Live(pattern_error_);
  names_->DescribeRows(list_, [this](int row) { return DescribeRow(row); });
}

void SearchPage::FocusFind() {
  if (find_ == nullptr) {
    return;
  }
  static_cast<void>(SetFocus(find_));
  static_cast<void>(SendMessageW(find_, EM_SETSEL, 0, -1));
}

bool SearchPage::PreTranslate(const MSG& message) {
  if (find_ == nullptr || message.hwnd != find_ || message.message != WM_KEYDOWN ||
      message.wParam != VK_RETURN) {
    return false;
  }
  // Timed as the Search button's WM_COMMAND is.
  const UiTask timed(*context_.dispatcher, L"Enter in Find");
  if (!closed_) {
    OnSearch();
  }
  return true;
}

int SearchPage::WidthOf(const BarControl& control) const {
  if (control.width > 0) {
    return text_ * control.width;
  }
  const bool check =
      (GetWindowLongPtrW(control.window, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX &&
      GetDlgCtrlID(control.window) != 0;
  return TextWidth(control.window) + (check ? text_ * kCheckBoxWidth : 0);
}

int SearchPage::LayoutRows(const std::vector<BarControl>& controls, HWND stretched, int top,
                           WindowMoves& moves) const {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int width = client.right - client.left;
  std::vector<int> widths;
  widths.reserve(controls.size());
  for (const BarControl& control : controls) {
    widths.push_back(WidthOf(control));
  }
  struct Row {
    std::size_t count = 0;
    int spare = 0;  // What its controls leave.
  };
  std::vector<Row> rows(1);
  int left = gap_;
  for (std::size_t i = 0; i < controls.size(); ++i) {
    const bool text = GetDlgCtrlID(controls.at(i).window) == 0 && i + 1 < controls.size();
    const int next = text ? gap_ + widths.at(i + 1) : 0;
    if (rows.back().count > 0 && left + widths.at(i) + next + gap_ > width) {
      rows.push_back({});
      left = gap_;
    }
    ++rows.back().count;
    left += widths.at(i) + gap_;
    rows.back().spare = std::max(0, width - left);
  }
  std::size_t next = 0;
  for (const Row& row : rows) {
    top += next == 0 ? 0 : row_ + gap_;
    left = gap_;
    for (const std::size_t end = next + row.count; next < end; ++next) {
      const BarControl& control = controls.at(next);
      const int right = left + widths.at(next) + (control.window == stretched ? row.spare : 0);
      const int height = control.combo ? row_ * kDropRows : row_;
      moves.Add(control.window, {.left = left, .top = top, .right = right, .bottom = top + height});
      left = right + gap_;
    }
  }
  return top;
}

void SearchPage::Layout() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int width = client.right - client.left;
  if (width == 0) {
    return;  // Not laid out yet: the window's size comes with WM_SIZE.
  }
  WindowMoves moves;
  std::vector<BarControl> bar{{.window = find_label_, .width = 0, .combo = false},
                              {.window = find_, .width = kButtonWidth, .combo = false},
                              {.window = regex_, .width = kToggleWidth, .combo = false}};
  bar.insert(bar.end(), filters_.begin(), filters_.end());
  bar.push_back({.window = search_, .width = kButtonWidth, .combo = false});
  bar.push_back({.window = cancel_, .width = kButtonWidth, .combo = false});
  bar.insert(bar.end(), actions_.begin(), actions_.end());
  const int bar_top = LayoutRows(bar, find_, gap_, moves);
  const std::vector<BarControl> snapshot{
      {.window = refresh_, .width = kButtonWidth, .combo = false},
      {.window = taken_, .width = kTakenWidth, .combo = false},
      {.window = auto_label_, .width = 0, .combo = false},
      {.window = auto_refresh_, .width = kAutoWidth, .combo = true},
      {.window = pattern_error_, .width = kPatternErrorWidth, .combo = false},
      {.window = count_, .width = kCountWidth, .combo = false}};
  const int top = LayoutRows(snapshot, pattern_error_, bar_top + row_ + gap_, moves);
  // The list, then the progress row at the bottom.
  const int list_top = top + row_ + gap_;
  const int status_top = std::max(list_top, static_cast<int>(client.bottom) - row_ - gap_);
  moves.Add(list_, {.left = 0,
                    .top = list_top,
                    .right = width,
                    .bottom = std::max(list_top, status_top - gap_)});
  const int progress = width - (text_ * kProgressWidth) - gap_;
  moves.Add(status_, {.left = gap_,
                      .top = status_top,
                      .right = std::max(gap_, progress - gap_),
                      .bottom = status_top + row_});
  moves.Add(
      progress_,
      {.left = progress, .top = status_top, .right = width - gap_, .bottom = status_top + row_});
  moves.Apply();
}

void SearchPage::OnCommand(WPARAM wparam) {
  const auto id = static_cast<int>(wparam & kLowWordMask);
  const auto code = static_cast<int>((wparam >> kHighWordShift) & kLowWordMask);
  if (syncing_ || closed_) {
    return;
  }
  switch (id) {
    case kFindId:
      if (code == EN_CHANGE) {
        OnFind(WindowText(find_));
      }
      break;
    case kRegexId:
      if (code == BN_CLICKED) {
        OnRegex(Checked(regex_));
      }
      break;
    case kAutoRefreshId:
      if (code == CBN_SELCHANGE) {
        const auto index = static_cast<std::size_t>(
            std::max<LRESULT>(SendMessageW(auto_refresh_, CB_GETCURSEL, 0, 0), 0));
        if (index < controllers::kAutoRefreshIntervals.size()) {
          OnAutoRefresh(controllers::kAutoRefreshIntervals.at(index));
        }
      }
      break;
    case kSearchId:
      OnSearch();
      break;
    case kCancelId:
      OnCancel();
      break;
    case kRefreshId:
      OnRefresh();
      break;
    default:
      OnFilter({.id = id, .code = code});
      break;
  }
}

LRESULT SearchPage::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  switch (message) {
    case WM_SIZE: {
      const UiTask timed(dispatcher, L"WM_SIZE");
      if (list_ != nullptr) {  // Null while the controls are created.
        Layout();
        RequestIcons();
      }
      return 0;
    }
    case WM_COMMAND: {
      const UiTask timed(dispatcher, L"WM_COMMAND");
      OnCommand(wparam);
      return 0;
    }
    case WM_NOTIFY:
      if (list_ != nullptr && std::bit_cast<const NMHDR*>(lparam)->hwndFrom == list_) {
        return OnListNotify(lparam);
      }
      break;
    case WM_CONTEXTMENU:
      if (std::bit_cast<HWND>(wparam) == list_) {
        // Not timed: the menu's modal loop runs inside.
        OnContextMenu(ContextMenuPoint(lparam));
        return 0;
      }
      break;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX: {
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
