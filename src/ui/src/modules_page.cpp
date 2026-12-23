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
#include "qi/services/checked_file.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/snapshot/module_snapshot.h"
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

// What the list leaves out of System's mapped files; empty when nothing.
[[nodiscard]] std::wstring SystemViewsText(const services::SystemViewsNote& note) {
  switch (note.read) {
    case snapshot::SystemViewsRead::kFailed:
      return Format(IDS_MODULES_VIEWS_FAILED, note.error);
    case snapshot::SystemViewsRead::kIncomplete:
      return Text(IDS_MODULES_VIEWS_INCOMPLETE);
    case snapshot::SystemViewsRead::kNoneNamed:
      return Text(IDS_MODULES_VIEWS_NONE_NAMED);
    case snapshot::SystemViewsRead::kRead:
      break;
  }
  if (note.unnamed == 0) {
    return {};
  }
  return note.unnamed == 1 ? Text(IDS_MODULES_VIEWS_UNNAMED_ONE)
                           : Format(IDS_MODULES_VIEWS_UNNAMED, note.unnamed);
}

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
  verify_ =
      MakeControl(L"BUTTON", IDS_MODULES_VERIFY, WS_TABSTOP | BS_AUTOCHECKBOX, kFirstFilterId + 2);
  unverified_only_ = MakeControl(L"BUTTON", IDS_MODULES_UNVERIFIED_ONLY,
                                 WS_TABSTOP | BS_AUTOCHECKBOX, kFirstFilterId + 3);
  AddFilter({.window = relocated_only_, .width = 0, .combo = false});
  AddFilter({.window = verify_, .width = 0, .combo = false});
  AddFilter({.window = unverified_only_, .width = 0, .combo = false});
}

void ModulesPage::ShowRows(const std::shared_ptr<const std::vector<FoundModule>>& rows,
                           const std::vector<std::uint32_t>& order) {
  if (rows) {
    ReplaceRows([this, &rows] { rows_ = rows; }, order);
    SearchEnded();  // The rows are whole: what is missing is gone.
  }
}

void ModulesPage::ShowState(const controllers::ModulesState& state) {
  const bool checked_changed = state.checked != state_.checked;
  state_ = state;
  Render();
  if (checked_changed && list() != nullptr) {  // The cells look them up.
    static_cast<void>(InvalidateRect(list(), nullptr, FALSE));
  }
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
                    .percent = std::nullopt,  // But for the checks, no share to show.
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
      if (const services::ModuleCheckProgress& checks = state_.checks; checks.files > 0) {
        shown.status = Format(IDS_MODULES_CHECKING, checks.checked, checks.files);
        shown.percent = static_cast<int>(checks.checked * detail::kPercent / checks.files);
      }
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
      if (const std::wstring note = SystemViewsText(state_.system_views); !note.empty()) {
        shown.status += (shown.status.empty() ? L"" : L"; ") + note;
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
  detail::SetChecked(verify_, state_.verify);
  detail::SetChecked(unverified_only_, state_.unverified_only);
  Enable(verify_, state_.enablement.enabled(ModuleCommand::kVerify));
  Enable(unverified_only_, state_.enablement.enabled(ModuleCommand::kUnverifiedOnly));
  Enable(mapped_views_, state_.enablement.enabled(ModuleCommand::kMappedViews));
  Enable(relocated_only_, state_.enablement.enabled(ModuleCommand::kRelocatedOnly));
}

ListRowKey ModulesPage::KeyOf(std::size_t row) const { return ModuleRowKey(rows_->at(row)); }

const enrich::FileFacts* ModulesPage::CheckedOf(const FoundModule& row) const {
  return snapshot::FindFacts(state_.checked.get(), FileKeyOf(row));
}

std::wstring ModulesPage::CellText(int row, ModuleColumn column) const {
  const std::optional<std::size_t> found = RowAt(row);
  return found ? ModuleCellText(rows_->at(*found), column, state_.nt_paths, words_,
                                CheckedOf(rows_->at(*found)))
               : std::wstring();
}

std::wstring ModulesPage::CellOf(const ListCell& cell) const {
  const std::optional<ModuleColumn> column = ColumnOf(kModulesTabColumns, cell.subitem);
  const FoundModule& row = rows_->at(cell.row);
  return column ? ModuleCellText(row, *column, state_.nt_paths, words_, CheckedOf(row))
                : std::wstring();
}

int ModulesPage::ImageOf(const ListCell& /*cell*/) const { return I_IMAGENONE; }

std::wstring ModulesPage::ReasonOf(std::size_t row) const {
  const FoundModule& module = rows_->at(row);
  const enrich::FileFacts* checked = CheckedOf(module);
  const bool verdict =
      (checked != nullptr && checked->signature) || (module.facts && module.facts->signature);
  return ModuleDescription(
      module, words_,
      verdict || services::FileOf(module).empty() ? std::wstring() : words_.signature_unchecked);
}

void ModulesPage::SetColumns(UINT dpi) { SetReportColumns(list(), kModulesTabColumns, dpi); }

void ModulesPage::ShowRowMenu(std::size_t row, POINT screen) {
  // Copied now: the rows can change while the menu is open.
  const FoundModule module = rows_->at(row);
  ShowModuleMenu(*context().dispatcher, hwnd(), screen,
                 state_.enablement.enabled(ModuleCommand::kCopyPath), module,
                 ModulePathOf(module, state_.nt_paths), location_,
                 {.enabled = verify_enabled_ && verify_enabled_(), .run = [this, &module] {
                    if (controller_ != nullptr) {
                      controller_->VerifySignature(module);
                    }
                  }});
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
  } else if (notice.id == GetDlgCtrlID(verify_)) {
    controller_->SetVerify(Checked(verify_));
  } else if (notice.id == GetDlgCtrlID(unverified_only_)) {
    controller_->SetUnverifiedOnly(Checked(unverified_only_));
  }
}

}  // namespace qi::ui
