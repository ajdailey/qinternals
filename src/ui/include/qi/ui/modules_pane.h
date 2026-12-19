#pragma once

#include <windows.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/process_modules_controller.h"
#include "qi/enrich/file_facts.h"
#include "qi/services/module_service.h"
#include "qi/ui/dialog.h"
#include "qi/ui/lower_pane.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/report_list.h"

namespace qi::ui {

// The lower pane's Modules view over ProcessModulesController. Columns: kModulesPaneColumns, the
// last, Verified, only while Verify Signatures is on; a process whose modules could not be read has
// one row that says why. The Module context menu holds Copy Path, Open File Location and Verify
// Signature. UI thread only.
class ModulesPane final : public LowerPane, public controllers::ProcessModulesView {
 public:
  // `state_changed` runs after the pane renders a state: the window's task list follows its checks.
  ModulesPane(const DialogContext& context, ProcessLookup processes,
              std::function<void(const controllers::ProcessModulesState&)> state_changed,
              FileLocationAction location);
  ModulesPane(const ModulesPane&) = delete;
  ModulesPane& operator=(const ModulesPane&) = delete;
  ModulesPane(ModulesPane&&) = delete;
  ModulesPane& operator=(ModulesPane&&) = delete;
  ~ModulesPane() override { Destroy(); }

  void Attach(controllers::ProcessModulesController& controller) noexcept {
    controller_ = &controller;
  }
  // Whether the menu's Verify Signature is enabled now.
  void SetVerifyEnabled(std::function<bool()> enabled) { verify_enabled_ = std::move(enabled); }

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
  void OnScreen(std::size_t first, std::size_t count) override;
  // What was checked of `row`'s file; null for nothing.
  [[nodiscard]] const enrich::FileFacts* CheckedOf(const services::FoundModule& row) const;

  std::function<void(const controllers::ProcessModulesState&)> state_changed_;
  FileLocationAction location_;
  std::function<bool()> verify_enabled_;
  controllers::ProcessModulesController* controller_ = nullptr;
  UINT dpi_ = USER_DEFAULT_SCREEN_DPI;
  ModuleCellWords words_;
  std::shared_ptr<const std::vector<services::FoundModule>> rows_ =
      std::make_shared<const std::vector<services::FoundModule>>();
  controllers::ProcessModulesState state_;
};

}  // namespace qi::ui
