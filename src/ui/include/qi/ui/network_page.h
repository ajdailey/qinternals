#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "qi/controllers/network_controller.h"
#include "qi/services/network_counters.h"
#include "qi/services/network_service.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/dialog.h"
#include "qi/ui/image_icons.h"
#include "qi/ui/list_columns.h"
#include "qi/ui/metrics.h"
#include "qi/ui/network_cells.h"
#include "qi/ui/window.h"

namespace qi::workers {
class Workers;
}  // namespace qi::workers

namespace qi::ui {

// The Network tab's page: the filter row (label, edit, Clear, the TCP, UDP and Listening boxes, row
// count) over a virtual list (LVS_OWNERDATA) of the rows NetworkController has arranged. It renders
// the controller's rows, names, counts and state and forwards input: the filter and the boxes, a
// header click, drag or width, and the remote addresses of the rows on screen after an update or a
// scroll, from a deferred task once per loop turn. A cell's text and colors are looked up while the
// list paints (network_cells.h); nothing is loaded then. A new, changed or closed row is filled
// with the palette's mark until the next rows show. The selected row stays selected by its
// snapshot::EndpointId across new rows. The Network endpoint context menu holds Copy and Copy
// Address. UI thread only.
class NetworkPage final : public Window, public controllers::NetworkView {
 public:
  // `state_changed` runs after the page renders a state: the window's menus and status row show
  // parts of it. `workers` and the dispatcher of `context` outlive the page.
  NetworkPage(const DialogContext& context, workers::Workers& workers,
              std::function<void(const controllers::NetworkState&)> state_changed);
  NetworkPage(const NetworkPage&) = delete;
  NetworkPage& operator=(const NetworkPage&) = delete;
  NetworkPage(NetworkPage&&) = delete;
  NetworkPage& operator=(NetworkPage&&) = delete;
  ~NetworkPage() override;

  // Creates the page hidden in `parent`, with its controls in `font`; the caller then sets the
  // metrics, which give the list its columns. False on failure.
  [[nodiscard]] bool Create(HWND parent, HFONT font);
  void Attach(controllers::NetworkController& controller) noexcept { controller_ = &controller; }
  // Sizes for `metrics`' DPI: the columns scale with it and the program icon with its side.
  void SetMetrics(const Metrics& metrics);
  // The Process column's icon, in the theme's ink. The caller's icon stays until the next call.
  void SetProgramIcon(HICON icon);
  // Gives the controls their accessible names, and each row its description. Once, after the
  // window's first show.
  void NameControls();
  [[nodiscard]] bool named() const noexcept { return names_ != nullptr; }
  // The window ends: no input reaches the controller any more.
  void Close() noexcept;

  // controllers::NetworkView.
  void ShowRows(const std::shared_ptr<const services::NetworkRows>& rows) override;
  void ShowNames(const std::shared_ptr<const services::AddressNameMap>& names) override;
  void ShowCounters(const std::shared_ptr<const services::NetworkCounterTable>& counters) override;
  void ShowState(const controllers::NetworkState& state) override;

  // For the GUI tests.
  [[nodiscard]] HWND list() const noexcept { return list_; }
  [[nodiscard]] HWND filter() const noexcept { return filter_; }
  [[nodiscard]] HWND clear() const noexcept { return clear_; }
  [[nodiscard]] HWND tcp() const noexcept { return tcp_; }
  [[nodiscard]] HWND udp() const noexcept { return udp_; }
  [[nodiscard]] HWND listening() const noexcept { return listening_; }
  [[nodiscard]] HWND count() const noexcept { return count_; }
  [[nodiscard]] const std::shared_ptr<const services::NetworkRows>& rows() const noexcept {
    return rows_;
  }
  [[nodiscard]] const NetworkListColumns& columns() const noexcept { return columns_; }
  // The text of display row `index` in `column`, as the list shows it.
  [[nodiscard]] std::wstring CellAt(int index, snapshot::NetworkColumn column) const;
  // The description display row `index` reads out.
  [[nodiscard]] std::wstring DescribeRow(int index) const;

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void CreateList();
  void Layout();
  void OnCommand(int id, int code);
  // The filter the edit and the boxes hold, sent to the controller.
  void SendFilter();
  // `lparam` is the WM_NOTIFY parameter: an NMHDR at the start of the list's structure.
  [[nodiscard]] LRESULT OnListNotify(LPARAM lparam);
  void OnDisplayInfo(LVITEMW& item) const;
  [[nodiscard]] LRESULT OnCustomDraw(NMLVCUSTOMDRAW& draw) const;
  // The Network endpoint context menu at `screen` (-1, -1: the keyboard's).
  void OnContextMenu(POINT screen);
  void ShowSortArrow();
  // Sends the list's columns, as a header drag or a width change left them, to the controller from
  // a deferred task: the header sends its notice before the change is done.
  void SendColumns();
  // Tells the controller the remote addresses of the rows on screen, from a deferred task, once per
  // loop turn.
  void RequestOnScreen();
  // Selects the row of `selected`, where it is now; none when it is gone.
  void Reselect(const std::optional<snapshot::EndpointId>& selected);
  // The row at display index `index`; null past the end.
  [[nodiscard]] const services::ShownEndpoint* RowAt(int index) const;
  [[nodiscard]] NetworkCellSource Source() const;

  DialogContext context_;
  std::function<void(const controllers::NetworkState&)> state_changed_;
  NetworkCellWords words_;
  NetworkListColumns columns_;
  ImageIconCache icons_;          // Only the program icon, at index 0.
  HICON program_icon_ = nullptr;  // The window's icon cache owns it.
  std::unique_ptr<AccessibleNames> names_;
  controllers::NetworkController* controller_ = nullptr;
  HWND label_ = nullptr;
  HWND filter_ = nullptr;
  HWND clear_ = nullptr;
  HWND tcp_ = nullptr;
  HWND udp_ = nullptr;
  HWND listening_ = nullptr;
  HWND count_ = nullptr;
  HWND list_ = nullptr;
  UINT dpi_ = 0;
  int text_ = 0;
  int gap_ = 0;
  int row_ = 0;
  std::shared_ptr<const services::NetworkRows> rows_;
  std::shared_ptr<const services::AddressNameMap> names_seen_;
  std::shared_ptr<const services::NetworkCounterTable> counters_;
  controllers::NetworkState state_;
  bool on_screen_queued_ = false;                          // A RequestOnScreen task is queued.
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the page.
};

}  // namespace qi::ui
