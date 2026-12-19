#pragma once

#include <windows.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "qi/common/process_key.h"
#include "qi/controllers/handles_controller.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/dialog.h"
#include "qi/ui/metrics.h"
#include "qi/ui/report_list.h"
#include "qi/ui/window.h"

namespace qi::ui {

// The frame of the Processes tab's lower pane views (HandlesPane, ModulesPane): a title naming the
// process and the query's state over a virtual list of the rows the view's controller shows. The
// selection and the scroll stay on the same rows across a requery (ListAnchor). A row's reason for
// missing data is its UI Automation description. A child of the Processes tab's page, which places
// it. Made after the window's first show, or when first shown; until then the derived pane keeps
// the rows and state the controller shows. UI thread only.
class LowerPane : public Window {
 public:
  // The process snapshot the Processes tab shows, for the process's name; null for none.
  using ProcessLookup = std::function<std::shared_ptr<const snapshot::ProcessSnapshot>()>;

  LowerPane(const LowerPane&) = delete;
  LowerPane& operator=(const LowerPane&) = delete;
  LowerPane(LowerPane&&) = delete;
  LowerPane& operator=(LowerPane&&) = delete;
  ~LowerPane() override = default;

  // Creates the pane hidden in `parent`, showing what the controller showed before. False on
  // failure.
  [[nodiscard]] bool Create(HWND parent);
  // After Create.
  void SetMetrics(const Metrics& metrics);
  // Gives the list its accessible name and each row its description. Once, after the window's
  // first show.
  void NameControls();
  // The window ends: nothing is rendered any more.
  void Close() noexcept { closed_ = true; }

  // The UI Automation description of a row.
  [[nodiscard]] std::wstring DescribeRow(int row) const;

  // For the GUI tests.
  [[nodiscard]] HWND title() const noexcept { return title_; }
  [[nodiscard]] HWND list() const noexcept { return list_; }
  [[nodiscard]] std::size_t row_count() const { return RowCount(); }

 protected:
  // What the title shows of the controller's state.
  struct TitleShown {
    std::optional<ProcessKey> process;
    controllers::SearchState search = controllers::SearchState::kIdle;
    std::wstring failure;
    std::wstring count;  // The row count's text.
  };
  // String ids: the list's accessible name, the title ({0} the process, {1} its PID) and its text
  // while a query runs.
  struct Identity {
    int list_name;
    int title;
    int reading;
  };

  LowerPane(const DialogContext& context, ProcessLookup processes, const Identity& identity);

  // The derived destructor calls it: the window goes while the virtual calls below still reach
  // the derived pane.
  void Destroy() noexcept;

  // The rows, by display index.
  [[nodiscard]] virtual std::size_t RowCount() const = 0;
  [[nodiscard]] virtual ListRowKey KeyOf(std::size_t row) const = 0;
  [[nodiscard]] virtual std::wstring CellOf(const ListCell& cell) const = 0;
  // The image of a cell; I_IMAGENONE for none.
  [[nodiscard]] virtual int ImageOf(const ListCell& cell) const = 0;
  // Why `row` lacks data; empty when it lacks none.
  [[nodiscard]] virtual std::wstring ReasonOf(std::size_t row) const = 0;
  virtual void SetColumns(UINT dpi) = 0;
  virtual void ShowRowMenu(std::size_t row, POINT screen) = 0;
  [[nodiscard]] virtual TitleShown Titled() const = 0;
  // `count` rows from `first` on are on screen, after the rows, the scroll or the size changed.
  virtual void OnScreen(std::size_t first, std::size_t count) = 0;

  // `take` makes another result the rows: the same rows stay selected and on top.
  void ReplaceRows(const std::function<void()>& take);
  // The state changed; `cells_changed`: so did the rows' text.
  void Render(bool cells_changed);
  [[nodiscard]] bool closed() const noexcept { return closed_; }
  [[nodiscard]] const DialogContext& context() const noexcept { return context_; }
  // `row` when it is one of the rows; nullopt otherwise.
  [[nodiscard]] std::optional<std::size_t> RowAt(int row) const;

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void Layout();
  void OnDisplayInfo(LVITEMW& item) const;
  void OnContextMenu(POINT screen);
  void ShowTitle();
  // Runs OnScreen from a deferred task, once per loop turn.
  void ReportOnScreen();

  DialogContext context_;
  ProcessLookup processes_;
  Identity identity_;
  std::unique_ptr<AccessibleNames> names_;
  HWND title_ = nullptr;
  HWND list_ = nullptr;
  int gap_ = 0;
  int row_ = 0;
  bool closed_ = false;
  bool reporting_ = false;                                 // A ReportOnScreen task is queued.
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the pane.
};

}  // namespace qi::ui
