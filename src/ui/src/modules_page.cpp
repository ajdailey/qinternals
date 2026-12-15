#include "qi/ui/modules_page.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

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
#include "qi/controllers/modules_controller.h"
#include "qi/services/module_service.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using controllers::ModuleCommand;
using controllers::SearchState;
using detail::Checked;
using services::FoundModule;
using services::ModuleColumn;

}  // namespace

ModulesPage::ModulesPage(const DialogContext& context, workers::Workers& workers,
                         ProcessLookup processes,
                         std::function<void(const controllers::ModulesState&)> state_changed,
                         FileLocationAction location)
    : SearchPage(context, workers, std::move(processes),
                 {.window_class = L"QInternalsModulesPage",
                  .find_name = IDS_MODULES_FIND_NAME,
                  .list_name = IDS_MODULES_LIST_NAME}),
      state_changed_(std::move(state_changed)),
      location_(std::move(location)),
      words_(ModuleCellWords::Load()) {}

void ModulesPage::CreateFilters() {
  mapped_views_ = MakeControl(L"BUTTON", IDS_MODULES_MAPPED_VIEWS, WS_TABSTOP | BS_AUTOCHECKBOX,
                              kFirstFilterId);
  relocated_only_ = MakeControl(L"BUTTON", IDS_MODULES_RELOCATED_ONLY, WS_TABSTOP | BS_AUTOCHECKBOX,
                                kFirstFilterId + 1);
  AddFilter({.window = mapped_views_, .width = 0, .combo = false});
  AddFilter({.window = relocated_only_, .width = 0, .combo = false});
}

void ModulesPage::ShowRows(const std::shared_ptr<const std::vector<FoundModule>>& rows,
                           const std::vector<std::uint32_t>& order) {
  if (rows) {
    ReplaceRows([this, &rows] { rows_ = rows; }, order);
    SearchEnded();  // The rows are whole: what is missing is gone.
  }
}

void ModulesPage::ShowState(const controllers::ModulesState& state) {
  state_ = state;
  Render();
  if (state_changed_) {
    state_changed_(state_);
  }
}

SearchShown ModulesPage::Shown() const {
  const auto on = [this](ModuleCommand command) { return state_.enablement.enabled(command); };
  SearchShown shown{.pattern = state_.query.pattern,
                    .regex = state_.query.regex,
                    .pattern_error = state_.pattern_error,
                    .taken = state_.taken,
                    .count = state_.found == 1 ? Text(IDS_MODULES_COUNT_ONE)
                                               : Format(IDS_MODULES_COUNT, state_.found),
                    .status = {},
                    .percent = std::nullopt,  // One result at the end: no share to show.
                    .auto_refresh = state_.auto_refresh,
                    .arrow = ArrowOf(kModulesTabColumns, state_.order),
                    .nt_paths = state_.nt_paths,
                    .enabled = {.find = on(ModuleCommand::kPattern),
                                .regex = on(ModuleCommand::kRegex),
                                .search = on(ModuleCommand::kSearch),
                                .cancel = on(ModuleCommand::kCancel),
                                .refresh = on(ModuleCommand::kRefresh),
                                .auto_refresh = on(ModuleCommand::kAutoRefresh),
                                .sort = on(ModuleCommand::kSort)}};
  switch (state_.search) {
    case SearchState::kSearching:
      shown.status = Text(IDS_MODULES_SEARCHING);
      break;
    case SearchState::kCanceled:
      shown.status = Text(IDS_HANDLES_CANCELED);
      break;
    case SearchState::kFailed:
      shown.status = Format(IDS_HANDLES_FAILED, state_.failure);
      break;
    case SearchState::kDone:
      if (const std::size_t failed = state_.failures.size(); failed > 0) {
        shown.status =
            failed == 1 ? Text(IDS_MODULES_NOT_READ_ONE) : Format(IDS_MODULES_NOT_READ, failed);
      }
      break;
    case SearchState::kIdle:
      break;
  }
  return shown;
}

void ModulesPage::ShowFilters() {
  detail::SetChecked(mapped_views_, state_.query.mapped_views);
  detail::SetChecked(relocated_only_, state_.query.relocated_only);
  Enable(mapped_views_, state_.enablement.enabled(ModuleCommand::kMappedViews));
  Enable(relocated_only_, state_.enablement.enabled(ModuleCommand::kRelocatedOnly));
}

ListRowKey ModulesPage::KeyOf(std::size_t row) const { return ModuleRowKey(rows_->at(row)); }

std::wstring ModulesPage::CellText(int row, ModuleColumn column) const {
  const std::optional<std::size_t> found = RowAt(row);
  return found ? ModuleCellText(rows_->at(*found), column, state_.nt_paths, words_)
               : std::wstring();
}

std::wstring ModulesPage::CellOf(const ListCell& cell) const {
  const std::optional<ModuleColumn> column = ColumnOf(kModulesTabColumns, cell.subitem);
  return column ? ModuleCellText(rows_->at(cell.row), *column, state_.nt_paths, words_)
                : std::wstring();
}

int ModulesPage::ImageOf(const ListCell& /*cell*/) const { return I_IMAGENONE; }

std::wstring ModulesPage::ReasonOf(std::size_t row) const {
  return ModuleReasonText(rows_->at(row), words_);
}

void ModulesPage::SetColumns(UINT dpi) { SetReportColumns(list(), kModulesTabColumns, dpi); }

void ModulesPage::ShowRowMenu(std::size_t row, POINT screen) {
  // Copied now: the rows can change while the menu is open.
  const FoundModule module = rows_->at(row);
  ShowModuleMenu(*context().dispatcher, hwnd(), screen,
                 state_.enablement.enabled(ModuleCommand::kCopyPath), module,
                 ModuleCellText(module, ModuleColumn::kPath, state_.nt_paths, words_), location_);
}

void ModulesPage::OnFind(std::wstring pattern) {
  if (controller_ != nullptr) {
    controller_->SetPattern(std::move(pattern));
  }
}

void ModulesPage::OnRegex(bool regex) {
  if (controller_ != nullptr) {
    controller_->SetRegex(regex);
  }
}

void ModulesPage::OnSearch() {
  if (controller_ != nullptr) {
    controller_->Search();
  }
}

void ModulesPage::OnCancel() {
  if (controller_ != nullptr) {
    controller_->Cancel();
  }
}

void ModulesPage::OnRefresh() {
  if (controller_ != nullptr) {
    controller_->Refresh();
  }
}

void ModulesPage::OnAutoRefresh(std::chrono::seconds interval) {
  if (controller_ != nullptr) {
    controller_->SetAutoRefresh(interval);
  }
}

void ModulesPage::OnHeader(int subitem) {
  const std::optional<ModuleColumn> column = ColumnOf(kModulesTabColumns, subitem);
  if (controller_ != nullptr && column) {
    controller_->SortBy(*column);
  }
}

void ModulesPage::OnFilter(const Notice& notice) {
  if (controller_ == nullptr || notice.code != BN_CLICKED) {
    return;
  }
  if (notice.id == GetDlgCtrlID(mapped_views_)) {
    controller_->SetMappedViews(Checked(mapped_views_));
  } else if (notice.id == GetDlgCtrlID(relocated_only_)) {
    controller_->SetRelocatedOnly(Checked(relocated_only_));
  }
}

}  // namespace qi::ui
