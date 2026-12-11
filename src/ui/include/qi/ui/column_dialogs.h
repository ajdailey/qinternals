#pragma once

#include <windows.h>

#include <functional>
#include <string>
#include <utility>

#include "qi/controllers/processes_controller.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/dialog.h"

namespace qi::ui {

// View > Columns, modal: every column the Processes tab offers, each with a check box. The Process
// column's stays checked. OK hands the layout on: the columns shown before keep their places.
class ColumnsDialog final : public Dialog {
 public:
  struct Callbacks {
    std::function<void(const snapshot::ColumnLayout&)> apply;
    std::function<void()> closed;  // OnClosed rules apply.
  };
  ColumnsDialog(const DialogContext& context, snapshot::ColumnLayout layout, Callbacks callbacks)
      : Dialog(context), layout_(std::move(layout)), callbacks_(std::move(callbacks)) {}

  [[nodiscard]] HWND list() const noexcept { return list_; }

 private:
  void OnCreate() override;
  void Layout(const RECT& client) override;
  bool OnCommand(int id, int code) override;
  LRESULT OnNotify(LPARAM lparam) override;
  void OnClosed() override;

  snapshot::ColumnLayout layout_;
  Callbacks callbacks_;
  HWND prompt_ = nullptr;
  HWND list_ = nullptr;
  HWND ok_ = nullptr;
  HWND cancel_ = nullptr;
  bool filled_ = false;
};

// View > Column Sets > Save Column Set, modal: a name for the columns shown. OK is enabled while
// the name has something left once cleaned (snapshot::CleanSetName). A refused save shows why under
// the name, and the dialog stays.
class SaveColumnSetDialog final : public Dialog {
 public:
  struct Callbacks {
    std::function<snapshot::ColumnSetRefusal(const std::wstring& name)> apply;
    std::function<void()> closed;  // OnClosed rules apply.
  };
  SaveColumnSetDialog(const DialogContext& context, Callbacks callbacks)
      : Dialog(context), callbacks_(std::move(callbacks)) {}

  [[nodiscard]] HWND name() const noexcept { return name_; }
  // Why the last save was refused; empty otherwise.
  [[nodiscard]] HWND reason() const noexcept { return reason_; }

 private:
  void OnCreate() override;
  void Layout(const RECT& client) override;
  bool OnCommand(int id, int code) override;
  void OnClosed() override;

  Callbacks callbacks_;
  HWND label_ = nullptr;
  HWND name_ = nullptr;
  HWND reason_ = nullptr;
  HWND ok_ = nullptr;
  HWND cancel_ = nullptr;
};

// View > Column Sets > Organize Column Sets, modal: the sets by name, with Rename (to the name in
// the box) and Delete, each applied at once; Show gives it the sets after a change. Enter in the
// box is Rename, not Close. A refused rename shows why under the box.
class ColumnSetsDialog final : public Dialog {
 public:
  struct Callbacks {
    std::function<snapshot::ColumnSetRefusal(const controllers::ColumnSetRename&)> rename;
    std::function<void(const std::wstring& name)> remove;
    std::function<void()> closed;  // OnClosed rules apply.
  };
  ColumnSetsDialog(const DialogContext& context, snapshot::ColumnSets sets, Callbacks callbacks)
      : Dialog(context), sets_(std::move(sets)), callbacks_(std::move(callbacks)) {}

  // Nothing when the list shows `sets` already.
  void Show(const snapshot::ColumnSets& sets);
  [[nodiscard]] HWND list() const noexcept { return list_; }
  [[nodiscard]] HWND name() const noexcept { return name_; }
  // Why the last rename was refused; empty otherwise.
  [[nodiscard]] HWND reason() const noexcept { return reason_; }

 private:
  void OnCreate() override;
  void Layout(const RECT& client) override;
  bool OnCommand(int id, int code) override;
  LRESULT OnNotify(LPARAM lparam) override;
  void OnClosed() override;
  // Lists sets_ and selects row `selected`, or the last.
  void Fill(int selected);
  // The selected set's name; empty without one.
  [[nodiscard]] std::wstring Selected() const;
  // Whether the box names the selected set anew.
  [[nodiscard]] bool CanRename() const;
  void Rename();
  void UpdateButtons();

  snapshot::ColumnSets sets_;
  Callbacks callbacks_;
  HWND list_ = nullptr;
  HWND label_ = nullptr;
  HWND name_ = nullptr;
  HWND reason_ = nullptr;
  HWND rename_ = nullptr;
  HWND delete_ = nullptr;
  HWND close_ = nullptr;
};

}  // namespace qi::ui
