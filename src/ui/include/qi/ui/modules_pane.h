#pragma once

#include <windows.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "qi/controllers/process_modules_controller.h"
#include "qi/services/module_service.h"
#include "qi/ui/dialog.h"
#include "qi/ui/lower_pane.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/report_list.h"

namespace qi::ui {

// The lower pane's Modules view over ProcessModulesController. Columns: kModulesPaneColumns; a
// process whose modules could not be read has one row that says why. The Module context menu holds
// Copy Path and Open File Location. UI thread only.
class ModulesPane final : public LowerPane, public controllers::ProcessModulesView {
 public:
  // `state_changed` runs after the pane renders a state: the window's status row counts its query.
  ModulesPane(const DialogContext& context, ProcessLookup processes,
              std::function<void(const controllers::ProcessModulesState&)> state_changed,
              FileLocationAction location);
  ModulesPane(const ModulesPane&) = delete;
  ModulesPane& operator=(const ModulesPane&) = delete;
  ModulesPane(ModulesPane&&) = delete;
  ModulesPane& operator=(ModulesPane&&) = delete;
  ~ModulesPane() override { Destroy(); }

  // controllers::ProcessModulesView.
  void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows) override;
  void ShowState(const controllers::ProcessModulesState& state) override;

  // The text of a cell as the list shows it.
  [[nodiscard]] std::wstring CellText(int row, services::ModuleColumn column) const;

 private:
  [[nodiscard]] std::size_t RowCount() const override { return rows_->size(); }
  [[nodiscard]] ListRowKey KeyOf(std::size_t row) const override;
  [[nodiscard]] std::wstring CellOf(const ListCell& cell) const override;
  [[nodiscard]] int ImageOf(const ListCell& cell) const override;
  [[nodiscard]] std::wstring ReasonOf(std::size_t row) const override;
  void SetColumns(UINT dpi) override;
  void ShowRowMenu(std::size_t row, POINT screen) override;
  [[nodiscard]] TitleShown Titled() const override;

  std::function<void(const controllers::ProcessModulesState&)> state_changed_;
  FileLocationAction location_;
  ModuleCellWords words_;
  std::shared_ptr<const std::vector<services::FoundModule>> rows_ =
      std::make_shared<const std::vector<services::FoundModule>>();
  controllers::ProcessModulesState state_;
};

}  // namespace qi::ui
