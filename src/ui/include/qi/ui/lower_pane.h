#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "qi/controllers/process_handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/dialog.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/metrics.h"
#include "qi/ui/window.h"

namespace qi::ui {

// The Processes tab's lower pane, Handles view: a title naming the process and the query's state
// over a virtual list of the rows ProcessHandlesController shows. Columns: Handle, Type with the
// type's icon, Name, Access, Object. The selection and the scroll stay on the same handles across a
// requery (HandleListAnchor). The Handle context menu holds Copy Name. A row whose name is
// unavailable gives the reason as its UI Automation description. A child of the Processes tab's
// page, which places it. Made after the window's first show, or when first shown; until then it
// keeps the rows and state the controller shows. UI thread only.
class LowerPane final : public Window, public controllers::ProcessHandlesView {
 public:
  // The process snapshot the Processes tab shows, for the process's name; null for none.
  using ProcessLookup = std::function<std::shared_ptr<const snapshot::ProcessSnapshot>()>;

  // `state_changed` runs after the pane renders a state: the window's status row counts its query.
  LowerPane(const DialogContext& context, ProcessLookup processes,
            std::function<void(const controllers::ProcessHandlesState&)> state_changed);
  LowerPane(const LowerPane&) = delete;
  LowerPane& operator=(const LowerPane&) = delete;
  LowerPane(LowerPane&&) = delete;
  LowerPane& operator=(LowerPane&&) = delete;
  ~LowerPane() override;

  // Creates the pane hidden in `parent`, showing what the controller showed before. False on
  // failure.
  [[nodiscard]] bool Create(HWND parent);
  // After Create, as SetTypeImages.
  void SetMetrics(const Metrics& metrics);
  // The handle type icons of the theme's ink (IconCache::HandleImages); the caller's list stays
  // until the next call.
  void SetTypeImages(HIMAGELIST images);
  // Gives the list its accessible name and each row its description. Once, after the window's
  // first show.
  void NameControls();
  // The window ends: no state is rendered any more.
  void Close() noexcept { closed_ = true; }

  // controllers::ProcessHandlesView.
  void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows) override;
  void ShowState(const controllers::ProcessHandlesState& state) override;

  // The text of a cell as the list shows it.
  [[nodiscard]] std::wstring CellText(int row, services::HandleColumn column) const;
  [[nodiscard]] std::wstring DescribeRow(int row) const;

  // For the GUI tests.
  [[nodiscard]] HWND title() const noexcept { return title_; }
  [[nodiscard]] HWND list() const noexcept { return list_; }
  [[nodiscard]] std::size_t row_count() const noexcept { return rows_ ? rows_->size() : 0; }

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void Layout();
  void OnDisplayInfo(LVITEMW& item) const;
  void OnContextMenu(POINT screen);
  [[nodiscard]] const services::FoundHandle* RowAt(int index) const;
  void ShowTitle();

  DialogContext context_;
  ProcessLookup processes_;
  std::function<void(const controllers::ProcessHandlesState&)> state_changed_;
  HandleCellWords words_;
  std::unique_ptr<AccessibleNames> names_;
  HWND title_ = nullptr;
  HWND list_ = nullptr;
  bool images_ = false;
  int gap_ = 0;
  int row_ = 0;
  std::shared_ptr<const std::vector<services::FoundHandle>> rows_;
  controllers::ProcessHandlesState state_;
  bool closed_ = false;
};

}  // namespace qi::ui
