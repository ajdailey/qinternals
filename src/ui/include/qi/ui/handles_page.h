#pragma once

#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "qi/controllers/handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/dialog.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/report_list.h"
#include "qi/ui/search_page.h"

namespace qi::ui {

// The Handles tab's page: a SearchPage over HandlesController with the filters Type and Unnamed and
// the action Modules, which takes the pattern to the Modules tab. Columns: Process with the
// executable's icon, PID, Handle, Type with the type's icon, Name. The Handle context menu holds
// Copy Name. UI thread only.
class HandlesPage final : public SearchPage, public controllers::HandlesView {
 public:
  // `state_changed` runs after the page renders a state: the window's menus show parts of it.
  // `find_in_modules` takes Find's pattern to the Modules tab. `workers` loads the icons; it
  // outlives the page.
  HandlesPage(const DialogContext& context, workers::Workers& workers, ProcessLookup processes,
              std::function<void(const controllers::HandlesState&)> state_changed,
              std::function<void(const services::HandleQuery&)> find_in_modules);
  HandlesPage(const HandlesPage&) = delete;
  HandlesPage& operator=(const HandlesPage&) = delete;
  HandlesPage(HandlesPage&&) = delete;
  HandlesPage& operator=(HandlesPage&&) = delete;
  ~HandlesPage() override { Destroy(); }

  void Attach(controllers::HandlesController& controller) noexcept { controller_ = &controller; }
  // The window ends: the icon loads are canceled and no input reaches the controller any more.
  void Close() noexcept {
    CloseInput();
    controller_ = nullptr;
  }

  // controllers::HandlesView.
  void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows,
                const std::vector<std::uint32_t>& order) override;
  void ShowOrder(const std::vector<std::uint32_t>& order) override { ReplaceOrder(order); }
  void ShowState(const controllers::HandlesState& state) override;

  // The text of a cell as the list shows it, by display row.
  [[nodiscard]] std::wstring CellText(int row, services::HandleColumn column) const;

  // For the GUI tests.
  [[nodiscard]] HWND type() const noexcept { return type_; }
  [[nodiscard]] HWND unnamed() const noexcept { return unnamed_; }
  [[nodiscard]] HWND in_modules() const noexcept { return in_modules_; }

 private:
  void CreateFilters() override;
  void CreateActions() override;
  void NameFilters(AccessibleNames& names) override;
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
  void ShowTypes(const std::vector<std::wstring>& types);

  std::function<void(const controllers::HandlesState&)> state_changed_;
  std::function<void(const services::HandleQuery&)> find_in_modules_;
  HandleCellWords words_;
  controllers::HandlesController* controller_ = nullptr;
  HWND type_label_ = nullptr;
  HWND type_ = nullptr;
  HWND unnamed_ = nullptr;
  HWND in_modules_ = nullptr;
  // The controller's rows, shared: the page keeps no copy.
  std::shared_ptr<const std::vector<services::FoundHandle>> rows_ =
      std::make_shared<const std::vector<services::FoundHandle>>();
  std::vector<std::wstring> shown_types_;  // The Type list's items after All.
  controllers::HandlesState state_;
};

}  // namespace qi::ui
