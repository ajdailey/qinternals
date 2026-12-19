#pragma once

#include <windows.h>

#include <functional>
#include <memory>

#include "qi/controllers/network_controller.h"
#include "qi/controllers/processes_controller.h"
#include "qi/ui/color_chooser.h"
#include "qi/ui/dialog.h"

namespace qi::ui {

class ColumnSetsDialog;

// The Processes tab's dialogs: Columns, Save Column Set, Organize Column Sets and Highlight Colors,
// and the Network tab's Columns. Each is modal, so one is open at a time; it starts from its
// controller's state and gives what the user accepts back to that controller. UI thread only.
class ProcessesDialogs {
 public:
  // `chooser` outlives the dialogs.
  ProcessesDialogs(const DialogContext& context, ColorChooser& chooser)
      : context_(context), chooser_(&chooser) {}
  ProcessesDialogs(const ProcessesDialogs&) = delete;
  ProcessesDialogs& operator=(const ProcessesDialogs&) = delete;
  ProcessesDialogs(ProcessesDialogs&&) = delete;
  ProcessesDialogs& operator=(ProcessesDialogs&&) = delete;
  ~ProcessesDialogs();

  // The controller the dialogs read and change, and the window the user opens them from.
  void Attach(controllers::ProcessesController& controller, HWND window) noexcept {
    controller_ = &controller;
    window_ = window;
  }

  // Each opens its dialog over the innermost modal of the window; nothing while one is open.
  void OpenColumns();
  void OpenSaveColumnSet();
  void OpenColumnSets();
  void OpenHighlights();
  // The Network tab's Columns; `network` outlives the dialog (Close).
  void OpenNetworkColumns(controllers::NetworkController& network);
  // The state changed: an open dialog that lists a part of it follows.
  void ShowState(const controllers::ProcessesState& state);
  void ApplyTheme();
  void Close();

  // The dialog open; null for none.
  [[nodiscard]] Dialog* open() const noexcept;

 private:
  void Open(std::unique_ptr<Dialog> dialog, int title, SIZE size, bool resizable);
  // The closed callback of a dialog: releases it from a task of its own.
  [[nodiscard]] std::function<void()> Release();

  DialogContext context_;
  ColorChooser* chooser_;
  controllers::ProcessesController* controller_ = nullptr;
  HWND window_ = nullptr;
  std::unique_ptr<Dialog> dialog_;
  ColumnSetsDialog* sets_ = nullptr;                       // dialog_, while it is that one.
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with this object.
};

}  // namespace qi::ui
