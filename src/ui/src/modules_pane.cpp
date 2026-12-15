#include "qi/ui/modules_pane.h"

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

#include "qi/controllers/process_modules_controller.h"
#include "qi/services/module_service.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {

using services::FoundModule;
using services::ModuleColumn;

ModulesPane::ModulesPane(const DialogContext& context, ProcessLookup processes,
                         std::function<void(const controllers::ProcessModulesState&)> state_changed,
                         FileLocationAction location)
    : LowerPane(context, std::move(processes),
                {.list_name = IDS_LOWER_MODULES_LIST_NAME,
                 .title = IDS_LOWER_MODULES_TITLE,
                 .reading = IDS_LOWER_MODULES_READING}),
      state_changed_(std::move(state_changed)),
      location_(std::move(location)),
      words_(ModuleCellWords::Load()) {}

void ModulesPane::ShowRows(const std::shared_ptr<const std::vector<FoundModule>>& rows) {
  if (!closed()) {
    ReplaceRows([this, &rows] {
      rows_ = rows ? rows : std::make_shared<const std::vector<FoundModule>>();
    });
  }
}

void ModulesPane::ShowState(const controllers::ProcessModulesState& state) {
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

LowerPane::TitleShown ModulesPane::Titled() const {
  return {.process = state_.process,
          .search = state_.search,
          .failure = state_.failure,
          .count = state_.found == 1 ? Text(IDS_MODULES_COUNT_ONE)
                                     : Format(IDS_MODULES_COUNT, state_.found)};
}

ListRowKey ModulesPane::KeyOf(std::size_t row) const { return ModuleRowKey(rows_->at(row)); }

std::wstring ModulesPane::CellText(int row, ModuleColumn column) const {
  const std::optional<std::size_t> found = RowAt(row);
  return found ? ModuleCellText(rows_->at(*found), column, state_.nt_paths, words_)
               : std::wstring();
}

std::wstring ModulesPane::CellOf(const ListCell& cell) const {
  const std::optional<ModuleColumn> column = ColumnOf(kModulesPaneColumns, cell.subitem);
  return column ? ModuleCellText(rows_->at(cell.row), *column, state_.nt_paths, words_)
                : std::wstring();
}

int ModulesPane::ImageOf(const ListCell& /*cell*/) const { return I_IMAGENONE; }

std::wstring ModulesPane::ReasonOf(std::size_t row) const {
  return ModuleReasonText(rows_->at(row), words_);
}

void ModulesPane::SetColumns(UINT dpi) { SetReportColumns(list(), kModulesPaneColumns, dpi); }

void ModulesPane::ShowRowMenu(std::size_t row, POINT screen) {
  // Copied now: the rows can change while the menu is open.
  const FoundModule module = rows_->at(row);
  ShowModuleMenu(*context().dispatcher, hwnd(), screen,
                 state_.enablement.enabled(controllers::ProcessModuleCommand::kCopyPath), module,
                 ModuleCellText(module, ModuleColumn::kPath, state_.nt_paths, words_), location_);
}

}  // namespace qi::ui
