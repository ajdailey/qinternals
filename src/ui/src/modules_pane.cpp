#include "qi/ui/modules_pane.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/process_modules_controller.h"
#include "qi/services/checked_file.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/redraw_pause.h"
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
  const bool cells_changed = state.nt_paths != state_.nt_paths || state.files != state_.files;
  const bool columns_changed = state.verify_signatures != state_.verify_signatures;
  state_ = state;
  if (columns_changed && list() != nullptr) {
    SetColumns(dpi_);
  }
  Render(cells_changed);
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

const enrich::FileFacts* ModulesPane::CheckedOf(const FoundModule& row) const {
  return snapshot::FindFacts(state_.files.get(), FileKeyOf(row));
}

void ModulesPane::OnScreen(std::size_t first, std::size_t count) {
  if (controller_ != nullptr) {
    controller_->ShowOnScreen(first, count);
  }
}

std::wstring ModulesPane::CellText(int row, ModuleColumn column) const {
  const std::optional<std::size_t> found = RowAt(row);
  return found ? ModuleCellText(rows_->at(*found), column, state_.nt_paths, words_,
                                CheckedOf(rows_->at(*found)))
               : std::wstring();
}

std::wstring ModulesPane::CellOf(const ListCell& cell) const {
  const std::optional<ModuleColumn> column = ColumnOf(kModulesPaneColumns, cell.subitem);
  const FoundModule& row = rows_->at(cell.row);
  return column ? ModuleCellText(row, *column, state_.nt_paths, words_, CheckedOf(row))
                : std::wstring();
}

int ModulesPane::ImageOf(const ListCell& /*cell*/) const { return I_IMAGENONE; }

std::wstring ModulesPane::ReasonOf(std::size_t row) const {
  const FoundModule& module = rows_->at(row);
  const enrich::FileFacts* facts = CheckedOf(module);
  std::wstring signature;
  if (state_.verify_signatures && (facts == nullptr || !facts->signature) &&
      !services::FileOf(module).empty()) {
    signature = std::ranges::binary_search(state_.files_stopped, FileKeyOf(module))
                    ? words_.signature_stopped
                    : words_.signature_checking;
  }
  return ModuleDescription(module, words_, signature);
}

void ModulesPane::SetColumns(UINT dpi) {
  // The widths the user set stay; a new DPI sets every one.
  const bool resized = dpi != dpi_;
  dpi_ = dpi;
  const RedrawPause pause(list());
  const int wanted =
      static_cast<int>(kModulesPaneColumns.size()) - (state_.verify_signatures ? 0 : 1);
  int shown = Header_GetItemCount(ListView_GetHeader(list()));
  if (shown > wanted) {
    static_cast<void>(ListView_DeleteColumn(list(), wanted));
    shown = wanted;
  }
  for (int i = resized ? 0 : shown; i < wanted; ++i) {
    const ModuleListColumn& column = kModulesPaneColumns.at(static_cast<std::size_t>(i));
    SetReportColumn(list(), i,
                    {.title = column.title, .width = column.width, .format = column.format}, dpi,
                    i < shown);
  }
}

void ModulesPane::ShowRowMenu(std::size_t row, POINT screen) {
  // Copied now: the rows can change while the menu is open.
  const FoundModule module = rows_->at(row);
  ShowModuleMenu(*context().dispatcher, hwnd(), screen,
                 state_.enablement.enabled(controllers::ProcessModuleCommand::kCopyPath), module,
                 ModulePathOf(module, state_.nt_paths), location_,
                 {.enabled = verify_enabled_ && verify_enabled_(), .run = [this, &module] {
                    if (controller_ != nullptr) {
                      controller_->VerifySignature(module);
                    }
                  }});
}

}  // namespace qi::ui
