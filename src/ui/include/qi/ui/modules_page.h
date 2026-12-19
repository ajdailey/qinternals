#pragma once

#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/modules_controller.h"
#include "qi/enrich/file_facts.h"
#include "qi/services/module_service.h"
#include "qi/ui/dialog.h"
#include "qi/ui/module_cells.h"
#include "qi/ui/report_list.h"
#include "qi/ui/search_page.h"

namespace qi::ui {

// The Modules tab's page: a SearchPage over ModulesController with the filters Mapped views,
// Relocated only, Verify and Not verified only, the last enabled with Verify. Columns:
// kModulesTabColumns, Process with the executable's icon. A search shows its rows when it
// completes; the rows shown before stay until then. A process whose modules could not be read has a
// row that says why while no filter is set, and is counted in the progress row. The Module context
// menu holds Copy Path, Open File Location and Verify Signature. UI thread only.
class ModulesPage final : public SearchPage, public controllers::ModulesView {
 public:
  // `state_changed` runs after the page renders a state: the window's counts show parts of it.
  // `workers` loads the icons; it outlives the page.
  ModulesPage(const DialogContext& context, workers::Workers& workers, ProcessLookup processes,
              std::function<void(const controllers::ModulesState&)> state_changed,
              FileLocationAction location);
  ModulesPage(const ModulesPage&) = delete;
  ModulesPage& operator=(const ModulesPage&) = delete;
  ModulesPage(ModulesPage&&) = delete;
  ModulesPage& operator=(ModulesPage&&) = delete;
  ~ModulesPage() override { Destroy(); }

  void Attach(controllers::ModulesController& controller) noexcept { controller_ = &controller; }
  // Whether the menu's Verify Signature is enabled now.
  void SetVerifyEnabled(std::function<bool()> enabled) { verify_enabled_ = std::move(enabled); }
  // The window ends: the icon loads are canceled and no input reaches the controller any more.
  void Close() noexcept {
    CloseInput();
    controller_ = nullptr;
  }

  // controllers::ModulesView.
  void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows,
                const std::vector<std::uint32_t>& order) override;
  void ShowOrder(const std::vector<std::uint32_t>& order) override { ReplaceOrder(order); }
  void ShowState(const controllers::ModulesState& state) override;

  // The text of a cell as the list shows it, by display row.
  [[nodiscard]] std::wstring CellText(int row, services::ModuleColumn column) const;

  // For the GUI tests.
  [[nodiscard]] HWND mapped_views() const noexcept { return mapped_views_; }
  [[nodiscard]] HWND relocated_only() const noexcept { return relocated_only_; }
  [[nodiscard]] HWND verify() const noexcept { return verify_; }
  [[nodiscard]] HWND unverified_only() const noexcept { return unverified_only_; }

 private:
  void CreateFilters() override;
  // What Verify Signature found of `row`; null for nothing.
  [[nodiscard]] const enrich::FileFacts* CheckedOf(const services::FoundModule& row) const;
  [[nodiscard]] SearchShown Shown() const override;
  void ShowFilters() override;
  [[nodiscard]] std::size_t RowCount() const override { return rows_->size(); }
  [[nodiscard]] ListRowKey KeyOf(std::size_t row) const override;
  [[nodiscard]] std::wstring CellOf(const ListCell& cell) const override;
  [[nodiscard]] int ImageOf(const ListCell& cell) const override;
  [[nodiscard]] std::wstring ReasonOf(std::size_t row) const override;
  void SetColumns(UINT dpi) override;
  void ShowRowMenu(std::size_t row, POINT screen) override;
  void OnFind(std::wstring pattern) override;
  void OnRegex(bool regex) override;
  void OnSearch() override;
  void OnCancel() override;
  void OnRefresh() override;
  void OnAutoRefresh(std::chrono::seconds interval) override;
  void OnHeader(int subitem) override;
  void OnFilter(const Notice& notice) override;

  std::function<void(const controllers::ModulesState&)> state_changed_;
  FileLocationAction location_;
  std::function<bool()> verify_enabled_;
  ModuleCellWords words_;
  controllers::ModulesController* controller_ = nullptr;
  HWND mapped_views_ = nullptr;
  HWND relocated_only_ = nullptr;
  HWND verify_ = nullptr;
  HWND unverified_only_ = nullptr;
  // The controller's rows, shared: the page keeps no copy.
  std::shared_ptr<const std::vector<services::FoundModule>> rows_ =
      std::make_shared<const std::vector<services::FoundModule>>();
  controllers::ModulesState state_;
};

}  // namespace qi::ui
