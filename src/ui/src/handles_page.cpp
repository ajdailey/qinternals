#include "qi/ui/handles_page.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "page_controls.h"
#include "qi/controllers/handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/icons.h"
#include "qi/ui/image_icons.h"
#include "qi/ui/redraw_pause.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using controllers::HandleCommand;
using controllers::SearchState;
using detail::Checked;
using detail::kPercent;
using services::FoundHandle;
using services::HandleColumn;

// Widths, in text heights.
constexpr int kTypeWidth = 9;
constexpr int kCheckWidth = 5;
constexpr int kButtonWidth = 5;

}  // namespace

HandlesPage::HandlesPage(const DialogContext& context, workers::Workers& workers,
                         ProcessLookup processes,
                         std::function<void(const controllers::HandlesState&)> state_changed,
                         std::function<void(const services::HandleQuery&)> find_in_modules)
    : SearchPage(context, workers, std::move(processes),
                 {.window_class = L"QInternalsHandlesPage",
                  .find_name = IDS_HANDLES_FIND_NAME,
                  .list_name = IDS_HANDLES_LIST_NAME}),
      state_changed_(std::move(state_changed)),
      find_in_modules_(std::move(find_in_modules)),
      words_(HandleCellWords::Load()) {}

void HandlesPage::CreateFilters() {
  type_label_ =
      MakeControl(L"STATIC", IDS_HANDLES_TYPE_LABEL, SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE, 0);
  type_ = MakeControl(WC_COMBOBOXW, 0, WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kFirstFilterId);
  unnamed_ =
      MakeControl(L"BUTTON", IDS_HANDLES_UNNAMED, WS_TABSTOP | BS_AUTOCHECKBOX, kFirstFilterId + 1);
  AddFilter({.window = type_label_, .width = 0, .combo = false});
  AddFilter({.window = type_, .width = kTypeWidth, .combo = true});
  AddFilter({.window = unnamed_, .width = kCheckWidth, .combo = false});
  ShowTypes({});
}

void HandlesPage::CreateActions() {
  in_modules_ = MakeControl(L"BUTTON", IDS_HANDLES_IN_MODULES, WS_TABSTOP | BS_PUSHBUTTON,
                            kFirstFilterId + 2);
  AddAction({.window = in_modules_, .width = kButtonWidth, .combo = false});
}

void HandlesPage::NameFilters(AccessibleNames& names) {
  names.Name(type_, Text(IDS_HANDLES_TYPE_NAME));
  names.Name(in_modules_, Text(IDS_HANDLES_IN_MODULES_NAME));
}

void HandlesPage::ShowRows(const std::shared_ptr<const std::vector<FoundHandle>>& rows,
                           const std::vector<std::uint32_t>& order) {
  if (!rows) {
    return;
  }
  if (rows == rows_) {
    RowsAppended();
  } else {
    ReplaceRows([this, &rows] { rows_ = rows; }, order);
  }
}

void HandlesPage::ShowState(const controllers::HandlesState& state) {
  if (state.search != SearchState::kSearching) {
    SearchEnded();  // Rows arrive only during a search.
  }
  state_ = state;
  Render();
  if (state_changed_) {
    state_changed_(state_);
  }
}

SearchShown HandlesPage::Shown() const {
  const bool searching = state_.search == SearchState::kSearching;
  const int percent =
      state_.total == 0 ? 0 : static_cast<int>(state_.done * kPercent / state_.total);
  const auto on = [this](HandleCommand command) { return state_.enablement.enabled(command); };
  SearchShown shown{.pattern = state_.query.pattern,
                    .regex = state_.query.regex,
                    .pattern_error = state_.pattern_error,
                    .taken = state_.taken,
                    .count = state_.found == 1 ? Text(IDS_HANDLES_COUNT_ONE)
                                               : Format(IDS_HANDLES_COUNT, state_.found),
                    .status = {},
                    .percent = searching ? std::optional(percent) : std::nullopt,
                    .auto_refresh = state_.auto_refresh,
                    .arrow = ArrowOf(kHandlesTabColumns, state_.order),
                    .nt_paths = state_.nt_paths,
                    .enabled = {.find = on(HandleCommand::kPattern),
                                .regex = on(HandleCommand::kRegex),
                                .search = on(HandleCommand::kSearch),
                                .cancel = on(HandleCommand::kCancel),
                                .refresh = on(HandleCommand::kRefresh),
                                .auto_refresh = on(HandleCommand::kAutoRefresh),
                                .sort = on(HandleCommand::kSort)}};
  if (searching) {
    shown.status = Format(IDS_HANDLES_SEARCHING, percent);
  } else if (state_.search == SearchState::kCanceled) {
    shown.status = Text(IDS_HANDLES_CANCELED);
  } else if (state_.search == SearchState::kFailed) {
    shown.status = Format(IDS_HANDLES_FAILED, state_.failure);
  }
  return shown;
}

void HandlesPage::ShowFilters() {
  detail::SetChecked(unnamed_, state_.query.unnamed);
  // An open drop-down keeps its items and highlight; the next state shows the change.
  if (SendMessageW(type_, CB_GETDROPPEDSTATE, 0, 0) == FALSE) {
    if (state_.types != shown_types_) {
      ShowTypes(state_.types);
    }
    const auto type = std::ranges::find(shown_types_, state_.query.type);
    const LRESULT index = state_.query.type.empty() || type == shown_types_.end()
                              ? 0
                              : 1 + (type - shown_types_.begin());
    if (SendMessageW(type_, CB_GETCURSEL, 0, 0) != index) {
      static_cast<void>(SendMessageW(type_, CB_SETCURSEL, static_cast<WPARAM>(index), 0));
    }
  }
  Enable(type_, state_.enablement.enabled(HandleCommand::kType));
  Enable(unnamed_, state_.enablement.enabled(HandleCommand::kUnnamed));
  Enable(in_modules_, state_.enablement.enabled(HandleCommand::kFindInModules));
}

void HandlesPage::ShowTypes(const std::vector<std::wstring>& types) {
  shown_types_ = types;
  // Each added string lays out the closed drop-down list again while the box draws.
  const RedrawPause pause(type_);
  static_cast<void>(SendMessageW(type_, CB_RESETCONTENT, 0, 0));
  const std::wstring all = Text(IDS_HANDLES_ALL_TYPES);
  static_cast<void>(SendMessageW(type_, CB_ADDSTRING, 0, std::bit_cast<LPARAM>(all.c_str())));
  for (const std::wstring& type : types) {
    static_cast<void>(SendMessageW(type_, CB_ADDSTRING, 0, std::bit_cast<LPARAM>(type.c_str())));
  }
}

ListRowKey HandlesPage::KeyOf(std::size_t row) const { return HandleRowKey(rows_->at(row)); }

std::wstring HandlesPage::CellText(int row, HandleColumn column) const {
  const std::optional<std::size_t> found = RowAt(row);
  return found ? HandleCellText(rows_->at(*found), column, state_.nt_paths, words_)
               : std::wstring();
}

std::wstring HandlesPage::CellOf(const ListCell& cell) const {
  const std::optional<HandleColumn> column = ColumnOf(kHandlesTabColumns, cell.subitem);
  return column ? HandleCellText(rows_->at(cell.row), *column, state_.nt_paths, words_)
                : std::wstring();
}

int HandlesPage::ImageOf(const ListCell& cell) const {
  if (ColumnOf(kHandlesTabColumns, cell.subitem) != HandleColumn::kType || !has_fixed_icons()) {
    return I_IMAGENONE;
  }
  return ImageIconCache::FixedIndex(
      static_cast<std::size_t>(HandleTypeIcon(rows_->at(cell.row).type)) -
      static_cast<std::size_t>(UiIcon::kHandleFile));
}

std::wstring HandlesPage::ReasonOf(std::size_t row) const {
  const FoundHandle& found = rows_->at(row);
  const std::wstring& name = state_.nt_paths ? found.nt_name : found.name;
  return name.empty() ? HandleReasonText(found, words_) : std::wstring();
}

void HandlesPage::SetColumns(UINT dpi) { SetReportColumns(list(), kHandlesTabColumns, dpi); }

void HandlesPage::ShowRowMenu(std::size_t row, POINT screen) {
  // Read now: the rows can change while the menu is open.
  ShowHandleMenu(*context().dispatcher, hwnd(), screen,
                 state_.enablement.enabled(HandleCommand::kCopyName),
                 HandleCellText(rows_->at(row), HandleColumn::kName, state_.nt_paths, words_));
}

void HandlesPage::OnFind(std::wstring pattern) {
  if (controller_ != nullptr) {
    controller_->SetPattern(std::move(pattern));
  }
}

void HandlesPage::OnRegex(bool regex) {
  if (controller_ != nullptr) {
    controller_->SetRegex(regex);
  }
}

void HandlesPage::OnSearch() {
  if (controller_ != nullptr) {
    controller_->Search();
  }
}

void HandlesPage::OnCancel() {
  if (controller_ != nullptr) {
    controller_->Cancel();
  }
}

void HandlesPage::OnRefresh() {
  if (controller_ != nullptr) {
    controller_->Refresh();
  }
}

void HandlesPage::OnAutoRefresh(std::chrono::seconds interval) {
  if (controller_ != nullptr) {
    controller_->SetAutoRefresh(interval);
  }
}

void HandlesPage::OnHeader(int subitem) {
  const std::optional<HandleColumn> column = ColumnOf(kHandlesTabColumns, subitem);
  if (controller_ != nullptr && column) {
    controller_->SortBy(*column);
  }
}

void HandlesPage::OnFilter(const Notice& notice) {
  if (controller_ == nullptr) {
    return;
  }
  if (notice.id == GetDlgCtrlID(type_) && notice.code == CBN_SELCHANGE) {
    const auto index =
        static_cast<std::size_t>(std::max<LRESULT>(SendMessageW(type_, CB_GETCURSEL, 0, 0), 0));
    controller_->SetType(index == 0 || index > shown_types_.size()
                             ? std::wstring()
                             : std::wstring(shown_types_.at(index - 1)));
  } else if (notice.id == GetDlgCtrlID(unnamed_) && notice.code == BN_CLICKED) {
    controller_->SetUnnamed(Checked(unnamed_));
  } else if (notice.id == GetDlgCtrlID(in_modules_) && notice.code == BN_CLICKED &&
             find_in_modules_ && state_.enablement.enabled(HandleCommand::kFindInModules)) {
    find_in_modules_(services::HandleQuery(state_.query));  // A copy: the tab change renders.
  }
}

}  // namespace qi::ui
