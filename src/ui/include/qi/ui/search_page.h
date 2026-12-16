#pragma once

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
#include <span>
#include <string>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/controllers/handles_controller.h"
#include "qi/query/regex_error.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/dialog.h"
#include "qi/ui/image_icons.h"
#include "qi/ui/metrics.h"
#include "qi/ui/report_list.h"
#include "qi/ui/window.h"

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::ui {

class WindowMoves;

// What the controls both search pages have show of their controller's state.
struct SearchShown {
  std::wstring pattern;
  bool regex = false;
  std::optional<query::RegexError> pattern_error;
  std::optional<std::chrono::system_clock::time_point> taken;
  std::wstring count;          // The row count's text.
  std::wstring status;         // The progress row's text.
  std::optional<int> percent;  // The progress bar's position; none hides the bar.
  std::chrono::seconds auto_refresh{0};
  SortArrow arrow;
  bool nt_paths = false;
  struct Enabled {
    bool find = false;
    bool regex = false;
    bool search = false;
    bool cancel = false;
    bool refresh = false;
    bool auto_refresh = false;
    bool sort = false;
  } enabled;
};

// The frame of the Handles and Modules tabs' pages: the Find bar (Find edit, the .* toggle, the
// derived page's filters, Search, Cancel), the snapshot row (Refresh, the snapshot's time,
// Auto-refresh, the reason a pattern is refused, the row count), a virtual list of the rows found,
// and the progress row. The derived page gives the rows, its filters and its controller's state,
// and forwards input; the list's first column is the process, with the executable's icon. A header
// click sorts. The selection and the scroll stay on the same rows across a sort, an Auto-refresh
// and a new search (ListAnchor). A row's reason for missing data is its UI Automation description;
// the pattern's refusal is a live region. Made when its tab is first selected; until then the
// derived page keeps what the controller shows. UI thread only.
class SearchPage : public Window {
 public:
  // The newest process snapshot the Processes tab arranged, for the executables' icons; null for
  // none.
  using ProcessLookup = std::function<std::shared_ptr<const snapshot::ProcessSnapshot>()>;

  SearchPage(const SearchPage&) = delete;
  SearchPage& operator=(const SearchPage&) = delete;
  SearchPage(SearchPage&&) = delete;
  SearchPage& operator=(SearchPage&&) = delete;
  ~SearchPage() override = default;

  // Creates the page hidden in `parent`, its controls in `font` and showing what the controller
  // showed before; the caller sets the icons, then the metrics, and places the page last, which
  // lays it out. False on failure.
  [[nodiscard]] bool Create(HWND parent, HFONT font);
  // After Create, as SetIcons and FocusFind.
  void SetMetrics(const Metrics& metrics);
  // The generic program icon and the icons the derived page's cells use (ImageIconCache's fixed
  // ones) of the theme's ink; the caller's icons stay until the next call.
  void SetIcons(HICON program, std::span<const HICON> fixed);
  // Gives the controls their accessible names and each row its description. Once, after the
  // window's first show.
  void NameControls();
  // The focus in Find, its text selected.
  void FocusFind();
  // Enter in Find runs Search. True when `message` was that key.
  [[nodiscard]] bool PreTranslate(const MSG& message);

  // The UI Automation description of a display row.
  [[nodiscard]] std::wstring DescribeRow(int row) const;

  // For the GUI tests.
  [[nodiscard]] HWND find() const noexcept { return find_; }
  [[nodiscard]] HWND regex() const noexcept { return regex_; }
  [[nodiscard]] HWND pattern_error() const noexcept { return pattern_error_; }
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
  [[nodiscard]] std::size_t row_count() const { return RowCount(); }

 protected:
  // What differs between the two pages' shared controls.
  struct Identity {
    const wchar_t* window_class;  // A literal.
    int find_name;                // String ids.
    int list_name;
  };
  // A WM_COMMAND of one of the derived page's controls.
  struct Notice {
    int id = 0;
    int code = 0;
  };
  // A control of the Find bar the derived page adds.
  struct BarControl {
    HWND window = nullptr;
    int width = 0;  // In text heights; 0: its text's width, and a check box's box.
    bool combo = false;
  };

  SearchPage(const DialogContext& context, workers::Workers& workers, ProcessLookup processes,
             const Identity& identity);
  // The derived destructor calls it: the window goes while the virtual calls below still reach
  // the derived page.
  void Destroy() noexcept;
  // The window ends: the icon loads are canceled and no input is forwarded any more.
  void CloseInput() noexcept;

  // The derived page's controls, made where they stand in the Tab order: the filters before Search,
  // the actions after Cancel. Their ids start at kFirstFilterId.
  static constexpr int kFirstFilterId = 220;
  virtual void CreateFilters() = 0;
  virtual void CreateActions() {}
  void AddFilter(const BarControl& control) { filters_.push_back(control); }
  void AddAction(const BarControl& control) { actions_.push_back(control); }
  // A child control of the page; `text` 0 for none.
  [[nodiscard]] HWND MakeControl(const wchar_t* type, int text, DWORD style, int id) const;
  // Gives a control just made the page's font, without a redraw.
  void SetNewFont(HWND control) const;
  virtual void NameFilters(AccessibleNames& names) { static_cast<void>(names); }
  // Enables `control`, or moves the focus off it and disables it.
  void Enable(HWND control, bool enabled) const;

  // The controller's state for the shared controls, and the derived page's own controls showing it.
  [[nodiscard]] virtual SearchShown Shown() const = 0;
  virtual void ShowFilters() = 0;
  // The state changed: the controls show it, once the page is made.
  void Render();
  // No search runs: what of the selection and the scroll is still missing stays so.
  void SearchEnded() { anchor_.reset(); }

  // The rows, by their index in the result.
  [[nodiscard]] virtual std::size_t RowCount() const = 0;
  [[nodiscard]] virtual ListRowKey KeyOf(std::size_t row) const = 0;
  [[nodiscard]] virtual std::wstring CellOf(const ListCell& cell) const = 0;
  // The image of a cell but the process's; I_IMAGENONE for none.
  [[nodiscard]] virtual int ImageOf(const ListCell& cell) const = 0;
  // Why `row` lacks data; empty when it lacks none.
  [[nodiscard]] virtual std::wstring ReasonOf(std::size_t row) const = 0;
  virtual void SetColumns(UINT dpi) = 0;
  virtual void ShowRowMenu(std::size_t row, POINT screen) = 0;
  [[nodiscard]] bool has_fixed_icons() const noexcept { return !fixed_icons_.empty(); }

  // `take` makes another result the rows, shown in `order` (as ReplaceOrder's; empty for the
  // result's own) in one step: the same rows stay selected and on top, without a pass through no
  // rows or through the result's own order.
  void ReplaceRows(const std::function<void()>& take, const std::vector<std::uint32_t>& order);
  // Rows were appended to the result: the rows shown keep their indexes.
  void RowsAppended();
  // The index of each row shown, in display order; rows past it follow in the result's order.
  void ReplaceOrder(const std::vector<std::uint32_t>& order);
  // The row shown at display index `index`; nullopt past the end.
  [[nodiscard]] std::optional<std::size_t> RowAt(int index) const;

  // Input; none arrives while the page sets a control itself or after CloseInput.
  virtual void OnFind(std::wstring pattern) = 0;
  virtual void OnRegex(bool regex) = 0;
  virtual void OnSearch() = 0;
  virtual void OnCancel() = 0;
  virtual void OnRefresh() = 0;
  virtual void OnAutoRefresh(std::chrono::seconds interval) = 0;
  virtual void OnHeader(int subitem) = 0;
  // A notice of one of the derived page's controls.
  virtual void OnFilter(const Notice& notice) = 0;

  [[nodiscard]] const DialogContext& context() const noexcept { return context_; }

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void CreateControls();
  void Layout();
  // Lays out `controls` from left to right over the page's width, from `top`, and returns the last
  // row's top. A control that does not fit starts another row, a static text with the control after
  // it; `stretched` takes what the others on its row leave. The places go to `moves`.
  [[nodiscard]] int LayoutRows(const std::vector<BarControl>& controls, HWND stretched, int top,
                               WindowMoves& moves) const;
  [[nodiscard]] int WidthOf(const BarControl& control) const;
  // WM_COMMAND from a control: its id in the low word, the notification in the high word.
  void OnCommand(WPARAM wparam);
  [[nodiscard]] LRESULT OnListNotify(LPARAM lparam);
  void OnDisplayInfo(LVITEMW& item) const;
  // The row's context menu at `screen` (-1, -1: under the selected row).
  void OnContextMenu(POINT screen);
  // The executable's path of `process` in the Processes tab's snapshot; empty for none.
  [[nodiscard]] std::wstring ImagePathOf(const ProcessKey& process) const;
  void SetItemCount();
  [[nodiscard]] ListRowKeyAt KeyLookup() const;
  void ShowShared(const SearchShown& shown);
  void ShowEnabled(const SearchShown::Enabled& enabled) const;
  // Asks for the icons of the rows on screen from a deferred task, once per loop turn.
  void RequestIcons();

  DialogContext context_;
  ProcessLookup processes_;
  Identity identity_;
  ImageIconCache icons_;
  HICON program_icon_ = nullptr;    // The window's icon cache owns it.
  std::vector<HICON> fixed_icons_;  // Likewise.
  std::unique_ptr<AccessibleNames> names_;
  HFONT font_ = nullptr;  // The new controls' font, while Create runs; the caller owns it.
  HWND find_label_ = nullptr;
  HWND find_ = nullptr;
  HWND regex_ = nullptr;
  std::vector<BarControl> filters_;
  HWND search_ = nullptr;
  HWND cancel_ = nullptr;
  std::vector<BarControl> actions_;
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
  std::vector<std::uint32_t> order_;  // Display index to row; rows past it in the result's order.
  // The selected and top rows of the result a search replaced, restored as its rows arrive.
  std::optional<ListAnchor> anchor_;
  SortArrow arrow_;            // The header's.
  bool nt_paths_ = false;      // The cells'.
  bool closed_ = false;        // CloseInput ran.
  bool syncing_ = false;       // The page sets a control itself: its notice is not input.
  bool icons_queued_ = false;  // A RequestIcons task is queued.
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the page.
};

}  // namespace qi::ui
