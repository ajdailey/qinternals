#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/processes_controller.h"
#include "qi/enrich/file_facts.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/dialog.h"
#include "qi/ui/header_text.h"
#include "qi/ui/image_icons.h"
#include "qi/ui/list_columns.h"
#include "qi/ui/metrics.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/window.h"

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::ui {

// The Processes tab's page: the filter row (label, edit, Clear, row count) over a virtual list
// (LVS_OWNERDATA) of the rows ProcessesController has arranged, and the lower pane under it, which
// takes 40% of the height below the filter row while shown. The Process context menu holds Show
// Handles, Show Modules and, for a process with a file, Verify Signature. It renders the
// controller's rows and state and forwards input: the filter text, a header click, drag or width,
// the selected row. A cell's text, icons, indent and colors are looked up while the list paints;
// nothing is loaded then. Each executable's icon comes from an ImageIconCache, asked for the rows
// on screen after an update or a scroll. UI thread only.
class ProcessesPage final : public Window, public controllers::ProcessesView {
 public:
  // `state_changed` runs after the page renders a state: the window's menus, toolbar and status
  // row show parts of it. `workers` loads the icons; both outlive the page. `columns` are the
  // list's first.
  ProcessesPage(const DialogContext& context, workers::Workers& workers,
                snapshot::ColumnLayout columns,
                std::function<void(const controllers::ProcessesState&)> state_changed);
  ProcessesPage(const ProcessesPage&) = delete;
  ProcessesPage& operator=(const ProcessesPage&) = delete;
  ProcessesPage(ProcessesPage&&) = delete;
  ProcessesPage& operator=(ProcessesPage&&) = delete;
  ~ProcessesPage() override;

  // Creates the page hidden in `parent`, with its controls; the caller sets their fonts, then the
  // metrics, which give the list its columns. False on failure.
  [[nodiscard]] bool Create(HWND parent);
  void Attach(controllers::ProcessesController& controller) noexcept { controller_ = &controller; }
  // Whether the Process menu's Verify Signature is enabled now.
  void SetVerifyEnabled(std::function<bool()> enabled) { verify_enabled_ = std::move(enabled); }
  // Sizes for `metrics`' DPI: the columns scale with it and the icons load again at its side.
  void SetMetrics(const Metrics& metrics);
  // Gives the filter and the list their accessible names, and each row its description: COM and the
  // annotation service start here. Once, after the window's first show.
  void NameControls();
  [[nodiscard]] bool named() const noexcept { return names_ != nullptr; }
  // The generic icon of the theme's ink, shown until a row's own icon loads. The caller's icon
  // stays until the next call.
  void SetProgramIcon(HICON icon);
  // The state icons of the theme's ink (IconCache::StateImages); the caller's list stays until the
  // next call.
  void SetStateImages(HIMAGELIST images);
  // The window ends: the icon loads are canceled and no input reaches the controller any more.
  void Close() noexcept;
  // `pane`, a child of the page, shows under the list while `shown`, in place of the one before;
  // the page places it. A null `pane` (not made yet) keeps its share empty.
  void SetLowerPane(HWND pane, bool shown);

  // controllers::ProcessesView.
  void ShowRows(const std::shared_ptr<const snapshot::ArrangedRows>& rows) override;
  void ShowState(const controllers::ProcessesState& state) override;

  // For the GUI tests.
  [[nodiscard]] HWND list() const noexcept { return list_; }
  [[nodiscard]] HWND filter() const noexcept { return filter_; }
  [[nodiscard]] HWND clear() const noexcept { return clear_; }
  [[nodiscard]] HWND count() const noexcept { return count_; }
  [[nodiscard]] const std::shared_ptr<const snapshot::ArrangedRows>& rows() const noexcept {
    return rows_;
  }
  [[nodiscard]] const ListColumns& columns() const noexcept { return columns_; }
  [[nodiscard]] const ImageIconCache& icons() const noexcept { return icons_; }

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void CreateList();
  void Layout();
  void OnCommand(int id, int code);
  // The Process context menu at `screen` (-1, -1: the keyboard's, under the selected row).
  void OnContextMenu(POINT screen);
  // `lparam` is the WM_NOTIFY parameter: an NMHDR at the start of the list's structure.
  [[nodiscard]] LRESULT OnListNotify(LPARAM lparam);
  void OnDisplayInfo(LVITEMW& item) const;
  [[nodiscard]] LRESULT OnCustomDraw(NMLVCUSTOMDRAW& draw) const;
  // Fills the columns of row `index` with `fill`, up to their edges, but for the Process column's
  // indent and icons. Before the list draws the cells.
  void FillColumns(int index, HDC dc, COLORREF fill) const;
  // The next row from `start`, wrapping, whose name starts with `text`; -1 for none. Typing in the
  // list asks for it.
  [[nodiscard]] int FindRow(const std::wstring& text, int start) const;
  // Sends the list's selected row to the controller.
  void OnSelected();
  // Selects the row of the state's selection, where it is now.
  void SyncSelection();
  void ShowSortArrow();
  // Sends the list's columns, as a header drag or a width change left them, to the controller from
  // a deferred task: the header sends its notice before the change is done.
  void SendColumns();
  // Asks for the icons of the rows on screen, and tells the controller which those are, from a
  // deferred task, once per loop turn.
  void RequestIcons();
  // The arranged row and its process at `index`; null past the end.
  [[nodiscard]] const snapshot::ArrangedRow* RowAt(int index) const;
  [[nodiscard]] const snapshot::ProcessRow* ProcessAt(int index) const;
  // What was checked of `process`'s file; null for nothing.
  [[nodiscard]] const enrich::FileFacts* FactsOf(const snapshot::ProcessRow& process) const;
  [[nodiscard]] std::wstring DescribeRow(int index) const;
  // Why `process`'s Verified Signer cell is empty; empty when it is not.
  [[nodiscard]] std::wstring SignerReason(const snapshot::ProcessRow& process,
                                          const enrich::FileFacts* file) const;

  DialogContext context_;
  std::function<void(const controllers::ProcessesState&)> state_changed_;
  std::function<bool()> verify_enabled_;
  CellWords words_;
  HeaderWords header_words_;
  ListColumns columns_;
  ImageIconCache icons_;
  HICON program_icon_ = nullptr;  // The window's icon cache owns it.
  std::unique_ptr<AccessibleNames> names_;
  controllers::ProcessesController* controller_ = nullptr;
  HWND label_ = nullptr;
  HWND filter_ = nullptr;
  HWND clear_ = nullptr;
  HWND count_ = nullptr;
  HWND list_ = nullptr;
  HWND lower_ = nullptr;  // The lower pane.
  bool lower_shown_ = false;
  UINT dpi_ = 0;
  int text_ = 0;
  int gap_ = 0;
  int row_ = 0;
  std::shared_ptr<const snapshot::ArrangedRows> rows_;
  controllers::ProcessesState state_;
  bool syncing_ = false;                                   // The page changes the selection itself.
  bool icons_queued_ = false;                              // A RequestIcons task is queued.
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the page.
};

}  // namespace qi::ui
