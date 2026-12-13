#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/controllers/handles_controller.h"
#include "qi/services/handle_service.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/dialog.h"
#include "qi/ui/handle_cells.h"
#include "qi/ui/image_icons.h"
#include "qi/ui/metrics.h"
#include "qi/ui/window.h"

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::ui {

// The Handles tab's page: the Find bar (Find edit, the .* toggle and the reason a pattern is
// refused, Type, Unnamed, Search, Cancel), the snapshot row (Refresh, the snapshot's time,
// Auto-refresh, the row count), a virtual list of the rows HandlesController found, and the
// progress row. It renders the controller's rows and state and forwards input. Columns: Process
// with the executable's icon, PID, Handle, Type with the type's icon, Name; a header click sorts,
// on a worker. The selection and the scroll stay on the same handles across a sort, an
// Auto-refresh and a new search (HandleListAnchor). The Handle context menu holds Copy Name. A row
// whose name is unavailable gives the reason as its UI Automation description; the pattern's
// refusal is a live region. Made when its tab is first selected; until then it keeps the rows,
// order and state the controller shows. UI thread only.
class HandlesPage final : public Window, public controllers::HandlesView {
 public:
  // The newest process snapshot the Processes tab arranged, for the executables' icons; null for
  // none.
  using ProcessLookup = std::function<std::shared_ptr<const snapshot::ProcessSnapshot>()>;

  // `state_changed` runs after the page renders a state: the window's menus show parts of it.
  // `workers` loads the icons; it outlives the page.
  HandlesPage(const DialogContext& context, workers::Workers& workers, ProcessLookup processes,
              std::function<void(const controllers::HandlesState&)> state_changed);
  HandlesPage(const HandlesPage&) = delete;
  HandlesPage& operator=(const HandlesPage&) = delete;
  HandlesPage(HandlesPage&&) = delete;
  HandlesPage& operator=(HandlesPage&&) = delete;
  ~HandlesPage() override;

  // Creates the page hidden in `parent`, with its controls showing what the controller showed
  // before; the caller sets their fonts, the icons, then the metrics. False on failure.
  [[nodiscard]] bool Create(HWND parent);
  void Attach(controllers::HandlesController& controller) noexcept { controller_ = &controller; }
  // After Create, as SetIcons and FocusFind.
  void SetMetrics(const Metrics& metrics);
  // The generic program icon and the handle type icons (kHandleIconCount) of the theme's ink; the
  // caller's icons stay until the next call.
  void SetIcons(HICON program, std::span<const HICON> types);
  // Gives the controls their accessible names and each row its description. Once, after the
  // window's first show.
  void NameControls();
  // Find Handle or DLL: the focus in Find, its text selected.
  void FocusFind();
  // Enter in Find runs Search. True when `message` was that key.
  [[nodiscard]] bool PreTranslate(const MSG& message);
  // The window ends: the icon loads are canceled and no input reaches the controller any more.
  void Close() noexcept;

  // controllers::HandlesView.
  void ShowRows(const std::shared_ptr<const std::vector<services::FoundHandle>>& rows) override;
  void ShowOrder(const std::vector<std::uint32_t>& order) override;
  void ShowState(const controllers::HandlesState& state) override;

  // The text of a cell as the list shows it, by display row.
  [[nodiscard]] std::wstring CellText(int row, services::HandleColumn column) const;
  // The UI Automation description of a display row.
  [[nodiscard]] std::wstring DescribeRow(int row) const;

  // For the GUI tests.
  [[nodiscard]] HWND find() const noexcept { return find_; }
  [[nodiscard]] HWND regex() const noexcept { return regex_; }
  [[nodiscard]] HWND pattern_error() const noexcept { return pattern_error_; }
  [[nodiscard]] HWND type() const noexcept { return type_; }
  [[nodiscard]] HWND unnamed() const noexcept { return unnamed_; }
  [[nodiscard]] HWND search() const noexcept { return search_; }
  [[nodiscard]] HWND cancel() const noexcept { return cancel_; }
  [[nodiscard]] HWND refresh() const noexcept { return refresh_; }
  [[nodiscard]] HWND taken() const noexcept { return taken_; }
  [[nodiscard]] HWND auto_refresh() const noexcept { return auto_refresh_; }
  [[nodiscard]] HWND count() const noexcept { return count_; }
  [[nodiscard]] HWND list() const noexcept { return list_; }
  [[nodiscard]] HWND status() const noexcept { return status_; }
  [[nodiscard]] HWND progress() const noexcept { return progress_; }
  [[nodiscard]] bool named() const noexcept { return names_ != nullptr; }
  [[nodiscard]] std::size_t row_count() const noexcept { return rows_->size(); }

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void CreateControls();
  void CreateList();
  void Layout();
  // WM_COMMAND from a control: its id in the low word, the notification in the high word.
  void OnCommand(WPARAM wparam);
  [[nodiscard]] LRESULT OnListNotify(LPARAM lparam);
  void OnDisplayInfo(LVITEMW& item) const;
  // The Handle context menu at `screen` (-1, -1: under the selected row).
  void OnContextMenu(POINT screen);
  // The row shown at display index `index`; null past the end.
  [[nodiscard]] const services::FoundHandle* RowAt(int index) const;
  // The executable's path of `row`'s process in the Processes tab's snapshot; empty for none.
  [[nodiscard]] std::wstring ImagePathOf(const services::FoundHandle& row) const;
  void SetItemCount();
  // RowAt as a HandleRowAt.
  [[nodiscard]] HandleRowAt RowLookup() const;
  // The controls show state_; `shown` is the state they showed.
  void ShowControls(const controllers::HandlesState& shown);
  void ShowTypes(const std::vector<std::wstring>& types);
  void ShowEnablement(const controllers::HandleEnablement& enablement);
  void ShowProgress(const controllers::HandlesState& state);
  // Asks for the icons of the rows on screen from a deferred task, once per loop turn.
  void RequestIcons();

  DialogContext context_;
  ProcessLookup processes_;
  std::function<void(const controllers::HandlesState&)> state_changed_;
  HandleCellWords words_;
  ImageIconCache icons_;
  HICON program_icon_ = nullptr;   // The window's icon cache owns it.
  std::vector<HICON> type_icons_;  // Likewise.
  std::unique_ptr<AccessibleNames> names_;
  controllers::HandlesController* controller_ = nullptr;
  HWND find_label_ = nullptr;
  HWND find_ = nullptr;
  HWND regex_ = nullptr;
  HWND type_label_ = nullptr;
  HWND type_ = nullptr;
  HWND unnamed_ = nullptr;
  HWND search_ = nullptr;
  HWND cancel_ = nullptr;
  HWND pattern_error_ = nullptr;
  HWND refresh_ = nullptr;
  HWND taken_ = nullptr;
  HWND auto_label_ = nullptr;
  HWND auto_refresh_ = nullptr;
  HWND count_ = nullptr;
  HWND list_ = nullptr;
  HWND status_ = nullptr;
  HWND progress_ = nullptr;
  UINT dpi_ = 0;
  int text_ = 0;
  int gap_ = 0;
  int row_ = 0;
  // The controller's rows, shared: the page keeps no copy.
  std::shared_ptr<const std::vector<services::FoundHandle>> rows_ =
      std::make_shared<const std::vector<services::FoundHandle>>();
  std::vector<std::uint32_t> order_;       // Display index to row; rows past it in the order found.
  std::vector<std::wstring> shown_types_;  // The Type list's items after All.
  // The selected and top rows of the result a search replaced, restored as its rows arrive.
  std::optional<HandleListAnchor> anchor_;
  controllers::HandlesState state_;
  bool syncing_ = false;       // The page sets a control itself: its notice is not input.
  bool icons_queued_ = false;  // A RequestIcons task is queued.
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the page.
};

}  // namespace qi::ui
