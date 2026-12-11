#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <functional>
#include <string>

#include "qi/ui/busy_cursor.h"
#include "qi/ui/metrics.h"
#include "qi/ui/modal_shells.h"
#include "qi/ui/theme.h"
#include "qi/ui/win32_dispatcher.h"
#include "qi/ui/window.h"

namespace qi::ui {

// What every dialog draws and registers with; each outlives the dialogs.
struct DialogContext {
  Theme* theme = nullptr;
  ModalShells* modals = nullptr;
  BusyCursor* busy = nullptr;
  Win32Dispatcher* dispatcher = nullptr;
};

// The helper every QInternals dialog and owned window is built on: owned by the window given to
// Open (for a modal, ModalShells::Owner of the window the user acted in, never null), the owner's
// two window icons, the theme (ApplyTheme follows a switch), the busy cursor, the window font at
// its DPI, Enter for IDOK and Escape and the close box for IDCANCEL. The control OnCreate gives the
// focus has it when the dialog opens, and the last one that had it when the dialog is activated
// again. A modal has no minimize box
// and disables its owner while it shows and registers with ModalShells; Close enables the owner
// before destroying the dialog, so the owner is activated. A modal opens only from a user action.
// UI thread only.
class Dialog : public Window {
 public:
  Dialog(const Dialog&) = delete;
  Dialog& operator=(const Dialog&) = delete;
  Dialog(Dialog&&) = delete;
  Dialog& operator=(Dialog&&) = delete;
  ~Dialog() override;

  // Creates and shows the dialog, centered on `owner`, with a client area of `size` logical
  // pixels; once per object (a closed dialog is not reopened: construct a new one). False when
  // the window cannot be created; a throw after that destroys the window (OnClosed runs).
  [[nodiscard]] bool Open(HWND owner, const std::wstring& title, SIZE size, bool modal,
                          bool resizable);
  // Closes the dialog; OnClosed runs once. Idempotent. A throw from OnClosing still closes it on
  // every path (IDOK, IDCANCEL, WM_CLOSE): the owner is enabled, the window destroyed and
  // OnClosed run before the exception leaves Close. A window destroyed without Close gets the same
  // release and OnClosed; destroying the object instead closes the window without OnClosed.
  void Close();
  // Restyles the dialog after a theme switch.
  void ApplyTheme();
  [[nodiscard]] bool modal() const noexcept { return modal_; }

 protected:
  explicit Dialog(const DialogContext& context) : Window(*context.dispatcher), context_(context) {}

  // Creates the controls; their fonts are set after it returns.
  virtual void OnCreate() = 0;
  // Places the controls in `client`.
  virtual void Layout(const RECT& client) = 0;
  // A WM_COMMAND; false leaves IDOK and IDCANCEL to close the dialog.
  virtual bool OnCommand(int /*id*/, int /*code*/) { return false; }
  // A WM_NOTIFY; `lparam` is its parameter, an NMHDR at the start of the control's structure.
  virtual LRESULT OnNotify(LPARAM /*lparam*/) { return 0; }
  // The theme changed: redraw what the theme does not reach.
  virtual void OnThemeChanged() {}
  // The dialog is closing; the window and its owner's state are unchanged yet.
  virtual void OnClosing() {}
  // The dialog closed; the window is destroyed. It must not destroy this object, which Close is
  // still running on: defer that (Win32Dispatcher::Defer).
  virtual void OnClosed() {}

  // A child control of `window_class` with `id`; null on failure.
  HWND AddControl(const wchar_t* window_class, const std::wstring& text, DWORD style, int id,
                  DWORD ex_style = 0);
  [[nodiscard]] const Metrics& metrics() const noexcept { return metrics_; }
  [[nodiscard]] const DialogContext& context() const noexcept { return context_; }

  // A button row ending at the right margin, in order; returns its top.
  int LayoutButtons(const RECT& client, std::initializer_list<HWND> buttons);

  // A derived dialog that takes a message leaves every other one to this.
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;

 private:
  void Relayout();
  // A modal's unregistration and its owner's enabling.
  void ReleaseOwner() noexcept;

  DialogContext context_;
  Metrics metrics_;
  HWND owner_ = nullptr;
  bool modal_ = false;
  bool closed_ = false;
};

// Copies `text` to the clipboard as CF_UNICODETEXT, owned by `window`; false on failure.
bool CopyText(HWND window, const std::wstring& text);

}  // namespace qi::ui
