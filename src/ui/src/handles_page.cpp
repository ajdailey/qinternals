#include "qi/ui/handles_page.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "handles_page_parts.h"
#include "qi/controllers/handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/icons.h"
#include "qi/ui/strings.h"
#include "qi/ui/theme.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using detail::Checked;
using detail::kPercent;
using detail::WindowText;

constexpr const wchar_t* kPageClass = L"QInternalsHandlesPage";
constexpr int kFindId = 200;
constexpr int kRegexId = 201;
constexpr int kTypeId = 202;
constexpr int kUnnamedId = 203;
constexpr int kSearchId = 204;
constexpr int kCancelId = 205;
constexpr int kRefreshId = 206;
constexpr int kAutoRefreshId = 207;
constexpr int kListId = 208;
constexpr unsigned kLowWordMask = 0xFFFF;
constexpr unsigned kHighWordShift = 16;
// Fixed widths, in text heights.
constexpr int kButtonWidth = 5;
constexpr int kToggleWidth = 2;
constexpr int kTypeWidth = 9;
constexpr int kCheckWidth = 5;
constexpr int kTakenWidth = 7;
constexpr int kAutoWidth = 4;
constexpr int kCountWidth = 7;
constexpr int kProgressWidth = 12;
constexpr int kDropRows = 12;  // A combo box's list, in rows.

[[nodiscard]] HMENU ControlId(int id) noexcept {
  return std::bit_cast<HMENU>(static_cast<std::intptr_t>(id));
}

// `text`'s width in `control`'s font.
[[nodiscard]] int TextWidth(HWND control, const std::wstring& text) {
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

HandlesPage::HandlesPage(const DialogContext& context, workers::Workers& workers,
                         ProcessLookup processes,
                         std::function<void(const controllers::HandlesState&)> state_changed)
    : Window(*context.dispatcher),
      context_(context),
      processes_(std::move(processes)),
      state_changed_(std::move(state_changed)),
      words_(HandleCellWords::Load()),
      icons_(workers, *context.dispatcher,
             [this] { static_cast<void>(InvalidateRect(list_, nullptr, FALSE)); }) {}

HandlesPage::~HandlesPage() {
  Close();
  names_.reset();  // While the annotated controls exist.
  if (hwnd() != nullptr) {
    static_cast<void>(DestroyWindow(hwnd()));
  }
}

bool HandlesPage::Create(HWND parent) {
  if (!Window::Create(kPageClass, WS_EX_CONTROLPARENT, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                      L"", parent, RECT{})) {
    return false;
  }
  CreateControls();
  CreateList();
  if (find_ == nullptr || list_ == nullptr) {
    // Destroyed with its controls: hwnd() is null again, so nothing treats the page as made.
    static_cast<void>(DestroyWindow(hwnd()));
    find_ = nullptr;
    list_ = nullptr;
    return false;
  }
  // What the controller showed before the page was made.
  ShowControls(controllers::HandlesState{});
  SetItemCount();
  return true;
}

void HandlesPage::CreateControls() {
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  const auto make = [this, instance](const wchar_t* type, int text, DWORD style, int id,
                                     DWORD ex_style = 0) {
    return CreateWindowExW(ex_style, type, text == 0 ? L"" : Text(text).c_str(),
                           WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd(),
                           id == 0 ? nullptr : ControlId(id), instance, nullptr);
  };
  constexpr DWORD kLabel = SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE;
  find_label_ = make(L"STATIC", IDS_HANDLES_FIND_LABEL, kLabel, 0);
  find_ = make(L"EDIT", 0, WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL, kFindId, WS_EX_CLIENTEDGE);
  regex_ = make(L"BUTTON", IDS_HANDLES_REGEX, WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, kRegexId);
  type_label_ = make(L"STATIC", IDS_HANDLES_TYPE_LABEL, kLabel, 0);
  type_ = make(WC_COMBOBOXW, 0, WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kTypeId);
  unnamed_ = make(L"BUTTON", IDS_HANDLES_UNNAMED, WS_TABSTOP | BS_AUTOCHECKBOX, kUnnamedId);
  search_ = make(L"BUTTON", IDS_HANDLES_SEARCH, WS_TABSTOP | BS_PUSHBUTTON, kSearchId);
  cancel_ = make(L"BUTTON", IDS_HANDLES_CANCEL, WS_TABSTOP | BS_PUSHBUTTON, kCancelId);
  refresh_ = make(L"BUTTON", IDS_HANDLES_REFRESH, WS_TABSTOP | BS_PUSHBUTTON, kRefreshId);
  taken_ = make(L"STATIC", 0, kLabel, 0);
  auto_label_ = make(L"STATIC", IDS_HANDLES_AUTO_LABEL, kLabel, 0);
  auto_refresh_ = make(WC_COMBOBOXW, 0, WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kAutoRefreshId);
  pattern_error_ = make(L"STATIC", 0, kLabel | SS_ENDELLIPSIS, 0);
  count_ = make(L"STATIC", 0, SS_RIGHT | SS_NOPREFIX | SS_CENTERIMAGE, 0);
  status_ = make(L"STATIC", 0, kLabel | SS_ENDELLIPSIS, 0);
  progress_ = make(PROGRESS_CLASSW, 0, 0, 0);
  static_cast<void>(SendMessageW(progress_, PBM_SETRANGE32, 0, kPercent));
  static_cast<void>(ShowWindow(progress_, SW_HIDE));
  for (const std::chrono::seconds interval : controllers::kAutoRefreshIntervals) {
    const std::wstring text = interval.count() == 0
                                  ? Text(IDS_HANDLES_AUTO_OFF)
                                  : Format(IDS_HANDLES_AUTO_SECONDS, interval.count());
    static_cast<void>(
        SendMessageW(auto_refresh_, CB_ADDSTRING, 0, std::bit_cast<LPARAM>(text.c_str())));
  }
  static_cast<void>(SendMessageW(auto_refresh_, CB_SETCURSEL, 0, 0));
  ShowTypes({});
}

void HandlesPage::CreateList() {
  list_ =
      CreateWindowExW(0, WC_LISTVIEWW, L"",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                          LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
                      0, 0, 0, 0, hwnd(), ControlId(kListId), GetModuleHandleW(nullptr), nullptr);
  if (list_ != nullptr) {
    static_cast<void>(ListView_SetExtendedListViewStyle(
        list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_SUBITEMIMAGES));
  }
}

void HandlesPage::SetMetrics(const Metrics& metrics) {
  dpi_ = metrics.dpi;
  text_ = metrics.text;
  gap_ = metrics.gap;
  row_ = metrics.row;
  AddHandleColumns(list_, kHandlesTabColumns, dpi_);
  ShowHandleSortArrow(list_, kHandlesTabColumns, state_.order);  // Columns made by the first call.
  if (metrics.icon != icons_.side()) {
    const wil::unique_himagelist old = icons_.Reset(metrics.icon, program_icon_, type_icons_);
    // The list keeps no share of it: LVS_SHAREIMAGELISTS.
    static_cast<void>(ListView_SetImageList(list_, icons_.images(), LVSIL_SMALL));
  }
  Layout();
  RequestIcons();
}

void HandlesPage::SetIcons(HICON program, std::span<const HICON> types) {
  const bool first = type_icons_.empty();
  program_icon_ = program;
  type_icons_.assign(types.begin(), types.end());
  if (first && icons_.side() != 0) {
    // The list SetMetrics made has no type icons yet: one with them in their places.
    const wil::unique_himagelist old = icons_.Reset(icons_.side(), program_icon_, type_icons_);
    static_cast<void>(ListView_SetImageList(list_, icons_.images(), LVSIL_SMALL));
  } else {
    icons_.SetGeneric(program);
    icons_.SetFixed(type_icons_);
  }
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  RequestIcons();
}

void HandlesPage::NameControls() {
  if (names_ || hwnd() == nullptr) {
    return;
  }
  names_ = std::make_unique<AccessibleNames>();
  names_->Name(find_, Text(IDS_HANDLES_FIND_NAME));
  names_->Name(regex_, Text(IDS_HANDLES_REGEX_NAME));
  names_->Name(type_, Text(IDS_HANDLES_TYPE_NAME));
  names_->Name(auto_refresh_, Text(IDS_HANDLES_AUTO_NAME));
  names_->Name(list_, Text(IDS_HANDLES_LIST_NAME));
  names_->Name(progress_, Text(IDS_HANDLES_PROGRESS_NAME));
  names_->Live(pattern_error_);
  names_->DescribeRows(list_, [this](int row) { return DescribeRow(row); });
}

void HandlesPage::FocusFind() {
  if (find_ == nullptr) {
    return;
  }
  static_cast<void>(SetFocus(find_));
  static_cast<void>(SendMessageW(find_, EM_SETSEL, 0, -1));
}

bool HandlesPage::PreTranslate(const MSG& message) {
  if (message.hwnd != find_ || message.message != WM_KEYDOWN || message.wParam != VK_RETURN) {
    return false;
  }
  // Timed as the Search button's WM_COMMAND is.
  const UiTask timed(*context_.dispatcher, L"Enter in Find");
  if (controller_ != nullptr) {
    controller_->Search();
  }
  return true;
}

void HandlesPage::Close() noexcept {
  controller_ = nullptr;
  icons_.Close();
}

void HandlesPage::Layout() {
  RECT client{};
  static_cast<void>(GetClientRect(hwnd(), &client));
  const int width = client.right - client.left;
  if (width == 0) {
    return;  // Not laid out yet: the window's size comes with WM_SIZE.
  }
  const auto place = [this](HWND control, int& left, int control_width, int top) {
    const bool combo = control == type_ || control == auto_refresh_;
    static_cast<void>(
        MoveWindow(control, left, top, control_width, combo ? row_ * kDropRows : row_, TRUE));
    left += control_width + gap_;
  };
  const int button = text_ * kButtonWidth;
  // Row 1: the Find bar; Find takes what the others leave.
  int top = gap_;
  const int find_label = TextWidth(find_label_, Text(IDS_HANDLES_FIND_LABEL));
  const int type_label = TextWidth(type_label_, Text(IDS_HANDLES_TYPE_LABEL));
  const int fixed = find_label + (text_ * kToggleWidth) + type_label + (text_ * kTypeWidth) +
                    (text_ * kCheckWidth) + (2 * button) + (9 * gap_);
  int left = gap_;
  place(find_label_, left, find_label, top);
  place(find_, left, std::max(text_ * kButtonWidth, width - fixed), top);
  place(regex_, left, text_ * kToggleWidth, top);
  place(type_label_, left, type_label, top);
  place(type_, left, text_ * kTypeWidth, top);
  place(unnamed_, left, text_ * kCheckWidth, top);
  place(search_, left, button, top);
  place(cancel_, left, button, top);
  // Row 2: the snapshot row; the pattern's refusal takes what the others leave.
  top += row_ + gap_;
  left = gap_;
  const int auto_label = TextWidth(auto_label_, Text(IDS_HANDLES_AUTO_LABEL));
  place(refresh_, left, button, top);
  place(taken_, left, text_ * kTakenWidth, top);
  place(auto_label_, left, auto_label, top);
  place(auto_refresh_, left, text_ * kAutoWidth, top);
  const int count = text_ * kCountWidth;
  place(pattern_error_, left, std::max(0, width - left - count - (2 * gap_)), top);
  place(count_, left, count, top);
  // The list, then the progress row at the bottom.
  const int list_top = top + row_ + gap_;
  const int status_top = std::max(list_top, static_cast<int>(client.bottom) - row_ - gap_);
  static_cast<void>(
      MoveWindow(list_, 0, list_top, width, std::max(0, status_top - gap_ - list_top), TRUE));
  const int progress = text_ * kProgressWidth;
  static_cast<void>(MoveWindow(status_, gap_, status_top,
                               std::max(0, width - progress - (3 * gap_)), row_, TRUE));
  static_cast<void>(
      MoveWindow(progress_, width - progress - gap_, status_top, progress, row_, TRUE));
}

void HandlesPage::OnCommand(WPARAM wparam) {
  const auto id = static_cast<int>(wparam & kLowWordMask);
  const auto code = static_cast<int>((wparam >> kHighWordShift) & kLowWordMask);
  if (syncing_ || controller_ == nullptr) {
    return;
  }
  switch (id) {
    case kFindId:
      if (code == EN_CHANGE) {
        controller_->SetPattern(WindowText(find_));
      }
      break;
    case kRegexId:
      if (code == BN_CLICKED) {
        controller_->SetRegex(Checked(regex_));
      }
      break;
    case kUnnamedId:
      if (code == BN_CLICKED) {
        controller_->SetUnnamed(Checked(unnamed_));
      }
      break;
    case kTypeId:
      if (code == CBN_SELCHANGE) {
        const auto index =
            static_cast<std::size_t>(std::max<LRESULT>(SendMessageW(type_, CB_GETCURSEL, 0, 0), 0));
        controller_->SetType(index == 0 || index > shown_types_.size()
                                 ? std::wstring()
                                 : std::wstring(shown_types_.at(index - 1)));
      }
      break;
    case kAutoRefreshId:
      if (code == CBN_SELCHANGE) {
        const auto index = static_cast<std::size_t>(
            std::max<LRESULT>(SendMessageW(auto_refresh_, CB_GETCURSEL, 0, 0), 0));
        if (index < controllers::kAutoRefreshIntervals.size()) {
          controller_->SetAutoRefresh(controllers::kAutoRefreshIntervals.at(index));
        }
      }
      break;
    case kSearchId:
      controller_->Search();
      break;
    case kCancelId:
      controller_->Cancel();
      break;
    case kRefreshId:
      controller_->Refresh();
      break;
    default:
      break;
  }
}

LRESULT HandlesPage::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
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
