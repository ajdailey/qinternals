// The Handles tab page's rows and state: what the list shows of each row, its icons and context
// menu, and what the controls show of HandlesController's state.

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
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "handles_page_parts.h"
#include "qi/controllers/handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/handles_page.h"
#include "qi/ui/icons.h"
#include "qi/ui/image_icons.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using controllers::HandleCommand;
using detail::kPercent;
using detail::SetChecked;
using detail::SetText;
using services::FoundHandle;
using services::HandleColumn;

}  // namespace

HandleRowAt HandlesPage::RowLookup() const {
  return [this](int index) { return RowAt(index); };
}

void HandlesPage::ShowRows(const std::shared_ptr<const std::vector<FoundHandle>>& rows) {
  if (!rows) {
    return;
  }
  if (list_ == nullptr) {  // Shown when the page is made.
    rows_ = rows;
    order_.clear();
    return;
  }
  if (rows == rows_) {
    SetItemCount();  // Appended: the rows shown keep their indexes.
    // A selection the user made since the search started wins over the one waiting.
    if (anchor_ && ListView_GetNextItem(list_, -1, LVNI_SELECTED) >= 0) {
      anchor_.reset();
    }
    if (anchor_) {
      anchor_->Restore(list_, static_cast<int>(rows_->size()), RowLookup());
      if (anchor_->done()) {
        anchor_.reset();
      }
    }
    return;
  }
  // Another result: the same handles stay selected and on top, without a pass through no rows. A
  // search's first rows are few: what they lack is restored as its rows arrive, until it ends.
  HandleListAnchor anchor = HandleListAnchor::Read(list_, RowLookup());
  rows_ = rows;
  order_.clear();
  SetItemCount();
  anchor.Restore(list_, static_cast<int>(rows_->size()), RowLookup());
  if (anchor.done()) {
    anchor_.reset();
  } else {
    anchor_ = anchor;
  }
}

void HandlesPage::ShowOrder(const std::vector<std::uint32_t>& order) {
  anchor_.reset();  // Restore requires appended rows only; a new order reads its own anchor.
  if (order.size() <= rows_->size() && list_ == nullptr) {
    order_ = order;  // Shown when the page is made.
  } else if (order.size() <= rows_->size()) {
    HandleListAnchor anchor = HandleListAnchor::Read(list_, RowLookup());
    order_ = order;
    anchor.Restore(list_, static_cast<int>(rows_->size()), RowLookup());
    static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
    RequestIcons();
  }
}

void HandlesPage::SetItemCount() {
  static_cast<void>(SendMessageW(list_, LVM_SETITEMCOUNT, rows_->size(),
                                 LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL));
  static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  RequestIcons();
}

void HandlesPage::ShowState(const controllers::HandlesState& state) {
  if (state.search != controllers::SearchState::kSearching) {
    anchor_.reset();  // Rows arrive only during a search.
  }
  const controllers::HandlesState shown = std::exchange(state_, state);
  if (list_ != nullptr) {
    ShowControls(shown);
  }
  if (state_changed_) {
    state_changed_(state_);
  }
}

void HandlesPage::ShowControls(const controllers::HandlesState& shown) {
  const controllers::HandlesState& state = state_;
  const bool order_changed = state.order != shown.order;
  const bool paths_changed = state.nt_paths != shown.nt_paths;
  {
    syncing_ = true;
    const auto synced = wil::scope_exit([this]() noexcept { syncing_ = false; });
    SetText(find_, state.query.pattern);
    SetChecked(regex_, state.query.regex);
    SetChecked(unnamed_, state.query.unnamed);
    // An open drop-down keeps its items and highlight; the next state shows the change.
    if (SendMessageW(type_, CB_GETDROPPEDSTATE, 0, 0) == FALSE) {
      if (state.types != shown_types_) {
        ShowTypes(state.types);
      }
      const auto type = std::ranges::find(shown_types_, state.query.type);
      const LRESULT type_index = state.query.type.empty() || type == shown_types_.end()
                                     ? 0
                                     : 1 + (type - shown_types_.begin());
      if (SendMessageW(type_, CB_GETCURSEL, 0, 0) != type_index) {
        static_cast<void>(SendMessageW(type_, CB_SETCURSEL, static_cast<WPARAM>(type_index), 0));
      }
    }
    const auto interval = std::ranges::find(controllers::kAutoRefreshIntervals, state.auto_refresh);
    const LRESULT interval_index = interval - controllers::kAutoRefreshIntervals.begin();
    if (SendMessageW(auto_refresh_, CB_GETDROPPEDSTATE, 0, 0) == FALSE &&
        SendMessageW(auto_refresh_, CB_GETCURSEL, 0, 0) != interval_index) {
      static_cast<void>(
          SendMessageW(auto_refresh_, CB_SETCURSEL, static_cast<WPARAM>(interval_index), 0));
    }
  }
  const std::wstring refusal = state.pattern_error ? PatternErrorText(*state.pattern_error) : L"";
  if (detail::WindowText(pattern_error_) != refusal) {
    SetText(pattern_error_, refusal);
    // A live region: a screen reader reads the refusal as it changes.
    NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, pattern_error_, OBJID_CLIENT, CHILDID_SELF);
  }
  SetText(taken_, state.taken ? Format(IDS_HANDLES_TAKEN, TimeOfDayText(*state.taken)) : L"");
  SetText(count_,
          state.found == 1 ? Text(IDS_HANDLES_COUNT_ONE) : Format(IDS_HANDLES_COUNT, state.found));
  ShowProgress(state);
  ShowEnablement(state.enablement);
  if (order_changed) {
    ShowHandleSortArrow(list_, kHandlesTabColumns, state.order);
  }
  if (paths_changed) {
    static_cast<void>(InvalidateRect(list_, nullptr, FALSE));
  }
}

void HandlesPage::ShowTypes(const std::vector<std::wstring>& types) {
  shown_types_ = types;
  static_cast<void>(SendMessageW(type_, CB_RESETCONTENT, 0, 0));
  const std::wstring all = Text(IDS_HANDLES_ALL_TYPES);
  static_cast<void>(SendMessageW(type_, CB_ADDSTRING, 0, std::bit_cast<LPARAM>(all.c_str())));
  for (const std::wstring& type : types) {
    static_cast<void>(SendMessageW(type_, CB_ADDSTRING, 0, std::bit_cast<LPARAM>(type.c_str())));
  }
}

void HandlesPage::ShowEnablement(const controllers::HandleEnablement& enablement) {
  const std::array<std::pair<HWND, HandleCommand>, 9> controls{{
      {find_, HandleCommand::kPattern},
      {regex_, HandleCommand::kRegex},
      {type_, HandleCommand::kType},
      {unnamed_, HandleCommand::kUnnamed},
      {search_, HandleCommand::kSearch},
      {cancel_, HandleCommand::kCancel},
      {refresh_, HandleCommand::kRefresh},
      {auto_refresh_, HandleCommand::kAutoRefresh},
      {list_, HandleCommand::kSort},
  }};
  for (const auto& [control, command] : controls) {
    const bool enabled = enablement.enabled(command);
    if (!enabled && GetFocus() == control) {
      // The focus moves on, so Tab keeps working.
      static_cast<void>(SetFocus(control == find_ ? list_ : find_));
    }
    static_cast<void>(EnableWindow(control, enabled ? TRUE : FALSE));
  }
}

void HandlesPage::ShowProgress(const controllers::HandlesState& state) {
  using controllers::SearchState;
  const bool searching = state.search == SearchState::kSearching;
  const int percent = state.total == 0 ? 0 : static_cast<int>(state.done * kPercent / state.total);
  switch (state.search) {
    case SearchState::kSearching:
      SetText(status_, Format(IDS_HANDLES_SEARCHING, percent));
      break;
    case SearchState::kCanceled:
      SetText(status_, Text(IDS_HANDLES_CANCELED));
      break;
    case SearchState::kFailed:
      SetText(status_, Format(IDS_HANDLES_FAILED, state.failure));
      break;
    case SearchState::kIdle:
    case SearchState::kDone:
      SetText(status_, L"");
      break;
  }
  static_cast<void>(SendMessageW(progress_, PBM_SETPOS, static_cast<WPARAM>(percent), 0));
  static_cast<void>(ShowWindow(progress_, searching ? SW_SHOW : SW_HIDE));
}

const FoundHandle* HandlesPage::RowAt(int index) const {
  if (index < 0 || std::cmp_greater_equal(index, rows_->size())) {
    return nullptr;
  }
  const auto display = static_cast<std::size_t>(index);
  const std::size_t row = display < order_.size() ? order_.at(display) : display;
  return row < rows_->size() ? &rows_->at(row) : nullptr;
}

std::wstring HandlesPage::ImagePathOf(const FoundHandle& row) const {
  const std::shared_ptr<const snapshot::ProcessSnapshot> processes =
      processes_ ? processes_() : nullptr;
  const snapshot::ProcessRow* process = processes ? processes->Find(row.process) : nullptr;
  if (process == nullptr || !process->image_path || !*process->image_path) {
    return {};
  }
  return **process->image_path;
}

std::wstring HandlesPage::CellText(int row, HandleColumn column) const {
  const FoundHandle* found = RowAt(row);
  return found != nullptr ? HandleCellText(*found, column, state_.nt_paths, words_)
                          : std::wstring();
}

std::wstring HandlesPage::DescribeRow(int row) const {
  const FoundHandle* found = RowAt(row);
  const std::wstring& name = found == nullptr  ? std::wstring()
                             : state_.nt_paths ? found->nt_name
                                               : found->name;
  return found != nullptr && name.empty() ? HandleReasonText(*found, words_) : std::wstring();
}

void HandlesPage::OnDisplayInfo(LVITEMW& item) const {
  const FoundHandle* row = RowAt(item.iItem);
  if (row == nullptr || item.iSubItem < 0 ||
      std::cmp_greater_equal(item.iSubItem, kHandlesTabColumns.size())) {
    return;
  }
  const HandleColumn column = kHandlesTabColumns.at(static_cast<std::size_t>(item.iSubItem)).column;
  if ((item.mask & LVIF_TEXT) != 0 && item.pszText != nullptr && item.cchTextMax > 0) {
    const std::wstring text = HandleCellText(*row, column, state_.nt_paths, words_);
    static_cast<void>(wcsncpy_s(item.pszText, static_cast<std::size_t>(item.cchTextMax),
                                text.c_str(), _TRUNCATE));
  }
  if ((item.mask & LVIF_IMAGE) != 0) {
    if (column == HandleColumn::kProcess) {
      item.iImage = icons_.IndexOf(ImagePathOf(*row));
    } else if (column == HandleColumn::kType && !type_icons_.empty()) {
      item.iImage = ImageIconCache::FixedIndex(static_cast<std::size_t>(HandleTypeIcon(row->type)) -
                                               static_cast<std::size_t>(UiIcon::kHandleFile));
    } else {
      item.iImage = I_IMAGENONE;
    }
  }
}

void HandlesPage::RequestIcons() {
  if (icons_queued_) {
    return;
  }
  context_.dispatcher->Defer(L"visible handle icons", [this, alive = std::weak_ptr<int>(alive_)] {
    if (alive.expired()) {
      return;
    }
    icons_queued_ = false;
    const int top = ListView_GetTopIndex(list_);
    const int shown = ListView_GetCountPerPage(list_) + 1;  // A row cut off at the bottom too.
    std::vector<std::wstring> paths;
    for (int i = top; i < top + shown; ++i) {
      if (const FoundHandle* row = RowAt(i); row != nullptr) {
        if (std::wstring path = ImagePathOf(*row); !path.empty()) {
          paths.push_back(std::move(path));
        }
      }
    }
    icons_.Show(paths);
  });
  icons_queued_ = true;
}

void HandlesPage::OnContextMenu(POINT screen) {
  const int index = ContextMenuRow(list_, screen);
  if (RowAt(index) != nullptr) {
    // Read now: the rows can change while the menu is open.
    ShowHandleMenu(*context_.dispatcher, hwnd(), screen,
                   state_.enablement.enabled(HandleCommand::kCopyName),
                   CellText(index, HandleColumn::kName));
  }
}

LRESULT HandlesPage::OnListNotify(LPARAM lparam) {
  Win32Dispatcher& dispatcher = *context_.dispatcher;
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  switch (header.code) {
    case LVN_GETDISPINFOW:
      OnDisplayInfo(std::bit_cast<NMLVDISPINFOW*>(lparam)->item);
      return 0;
    case LVN_ODCACHEHINT:
      RequestIcons();  // Sent before a paint with other rows on screen.
      return 0;
    case LVN_ODFINDITEMW:
      return -1;  // Typing in the list finds no row; 0 would select the first.
    case LVN_COLUMNCLICK: {
      const UiTask timed(dispatcher, L"LVN_COLUMNCLICK");
      const int subitem = std::bit_cast<const NMLISTVIEW*>(lparam)->iSubItem;
      if (controller_ != nullptr && subitem >= 0 &&
          std::cmp_less(subitem, kHandlesTabColumns.size())) {
        controller_->SortBy(kHandlesTabColumns.at(static_cast<std::size_t>(subitem)).column);
      }
      return 0;
    }
    default:
      return 0;
  }
}

}  // namespace qi::ui
