#include "qi/ui/handles_pane.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/process_handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/icons.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {

using services::FoundHandle;
using services::HandleColumn;

HandlesPane::HandlesPane(const DialogContext& context, ProcessLookup processes,
                         std::function<void(const controllers::ProcessHandlesState&)> state_changed)
    : LowerPane(context, std::move(processes),
                {.list_name = IDS_LOWER_LIST_NAME,
                 .title = IDS_LOWER_TITLE,
                 .reading = IDS_LOWER_SEARCHING}),
      state_changed_(std::move(state_changed)),
      words_(HandleCellWords::Load()) {}

void HandlesPane::SetTypeImages(HIMAGELIST images) {
  images_ = images != nullptr;
  static_cast<void>(ListView_SetImageList(list(), images, LVSIL_SMALL));
}

void HandlesPane::ShowRows(const std::shared_ptr<const std::vector<FoundHandle>>& rows) {
  if (!closed()) {
    ReplaceRows([this, &rows] {
      rows_ = rows ? rows : std::make_shared<const std::vector<FoundHandle>>();
    });
  }
}

void HandlesPane::ShowState(const controllers::ProcessHandlesState& state) {
  if (closed()) {
    return;
  }
  const bool paths_changed = state.nt_paths != state_.nt_paths;
  state_ = state;
  Render(paths_changed);
  if (state_changed_) {
    state_changed_(state_);
  }
}

LowerPane::TitleShown HandlesPane::Titled() const {
  return {.process = state_.process,
          .search = state_.search,
          .failure = state_.failure,
          .count = state_.found == 1 ? Text(IDS_HANDLES_COUNT_ONE)
                                     : Format(IDS_HANDLES_COUNT, state_.found)};
}

ListRowKey HandlesPane::KeyOf(std::size_t row) const { return HandleRowKey(rows_->at(row)); }

std::wstring HandlesPane::CellText(int row, HandleColumn column) const {
  const std::optional<std::size_t> found = RowAt(row);
  return found ? HandleCellText(rows_->at(*found), column, state_.nt_paths, words_)
               : std::wstring();
}

std::wstring HandlesPane::CellOf(const ListCell& cell) const {
  const std::optional<HandleColumn> column = ColumnOf(kLowerPaneColumns, cell.subitem);
  return column ? HandleCellText(rows_->at(cell.row), *column, state_.nt_paths, words_)
                : std::wstring();
}

int HandlesPane::ImageOf(const ListCell& cell) const {
  return ColumnOf(kLowerPaneColumns, cell.subitem) == HandleColumn::kType && images_
             ? static_cast<int>(HandleTypeIcon(rows_->at(cell.row).type)) -
                   static_cast<int>(UiIcon::kHandleFile)
             : I_IMAGENONE;
}

std::wstring HandlesPane::ReasonOf(std::size_t row) const {
  const FoundHandle& found = rows_->at(row);
  const std::wstring& name = state_.nt_paths ? found.nt_name : found.name;
  return name.empty() ? HandleReasonText(found, words_) : std::wstring();
}

void HandlesPane::SetColumns(UINT dpi) { SetReportColumns(list(), kLowerPaneColumns, dpi); }

void HandlesPane::ShowRowMenu(std::size_t row, POINT screen) {
  // Read now: the rows can change while the menu is open.
  ShowHandleMenu(*context().dispatcher, hwnd(), screen,
                 state_.enablement.enabled(controllers::ProcessHandleCommand::kCopyName),
                 HandleCellText(rows_->at(row), HandleColumn::kName, state_.nt_paths, words_));
}

}  // namespace qi::ui
