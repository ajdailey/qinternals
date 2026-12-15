#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "qi/controllers/process_handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/ui/dialog.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/lower_pane.h"
#include "qi/ui/report_list.h"

namespace qi::ui {

// The lower pane's Handles view over ProcessHandlesController. Columns: Handle, Type with the
// type's icon, Name, Access, Object. The Handle context menu holds Copy Name. UI thread only.
class HandlesPane final : public LowerPane, public controllers::ProcessHandlesView {
 public:
  // `state_changed` runs after the pane renders a state: the window's status row counts its query.
  HandlesPane(const DialogContext& context, ProcessLookup processes,
              std::function<void(const controllers::ProcessHandlesState&)> state_changed);
  HandlesPane(const HandlesPane&) = delete;
  HandlesPane& operator=(const HandlesPane&) = delete;
  HandlesPane(HandlesPane&&) = delete;
  HandlesPane& operator=(HandlesPane&&) = delete;
  ~HandlesPane() override { Destroy(); }

  // After Create: the handle type icons of the theme's ink (IconCache::HandleImages); the caller's
  // list stays until the next call.
  void SetTypeImages(HIMAGELIST images);

  // controllers::ProcessHandlesView.
  void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows) override;
  void ShowState(const controllers::ProcessHandlesState& state) override;

  // The text of a cell as the list shows it.
  [[nodiscard]] std::wstring CellText(int row, services::HandleColumn column) const;

 private:
  [[nodiscard]] std::size_t RowCount() const override { return rows_->size(); }
  [[nodiscard]] ListRowKey KeyOf(std::size_t row) const override;
  [[nodiscard]] std::wstring CellOf(const ListCell& cell) const override;
  [[nodiscard]] int ImageOf(const ListCell& cell) const override;
  [[nodiscard]] std::wstring ReasonOf(std::size_t row) const override;
  void SetColumns(UINT dpi) override;
  void ShowRowMenu(std::size_t row, POINT screen) override;
  [[nodiscard]] TitleShown Titled() const override;

  std::function<void(const controllers::ProcessHandlesState&)> state_changed_;
  HandleCellWords words_;
  bool images_ = false;
  std::shared_ptr<const std::vector<services::FoundHandle>> rows_ =
      std::make_shared<const std::vector<services::FoundHandle>>();
  controllers::ProcessHandlesState state_;
};

}  // namespace qi::ui
