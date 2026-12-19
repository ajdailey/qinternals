#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "qi/controllers/processes_controller.h"
#include "qi/snapshot/column_layout.h"
#include "qi/ui/dialog.h"

namespace qi::ui {

// One column a Columns dialog offers: its header, and whether the list shows it.
struct ColumnChoice {
  int title = 0;  // String id.
  bool shown = false;
};

// The choices of `heads`, a list's column table (each entry has `column` and `title`), for
// `layout`.
template <typename Layout, typename Head, std::size_t N>
[[nodiscard]] std::vector<ColumnChoice> ChoicesOf(const Layout& layout,
                                                  const std::array<Head, N>& heads) {
  std::vector<ColumnChoice> choices;
  choices.reserve(N);
  for (const Head& head : heads) {
    choices.push_back({.title = head.title, .shown = layout.Shows(head.column)});
  }
  return choices;
}

// `layout` showing the columns of `heads` at the indexes `chosen`.
template <typename Layout, typename Head, std::size_t N>
[[nodiscard]] Layout ChosenLayout(const Layout& layout, const std::array<Head, N>& heads,
                                  const std::vector<std::size_t>& chosen) {
  std::vector<typename Layout::ColumnId> columns;
  columns.reserve(chosen.size());
  for (const std::size_t index : chosen) {
    columns.push_back(heads.at(index).column);
  }
  return layout.WithShown(columns);
}

// View > Columns, modal: every column a list offers, each with a check box. The fixed column's
// stays checked. OK hands on the indexes checked; the caller keeps the columns shown before in
// their places.
class ColumnsDialog final : public Dialog {
 public:
  struct Callbacks {
    std::function<void(const std::vector<std::size_t>& chosen)> apply;
    std::function<void()> closed;  // OnClosed rules apply.
  };
  // `fixed` is the index of the column that stays.
  ColumnsDialog(const DialogContext& context, std::vector<ColumnChoice> choices, std::size_t fixed,
                Callbacks callbacks)
      : Dialog(context),
        choices_(std::move(choices)),
        fixed_(fixed),
        callbacks_(std::move(callbacks)) {}

  [[nodiscard]] HWND list() const noexcept { return list_; }

 private:
  void OnCreate() override;
  void Layout(const RECT& client) override;
  bool OnCommand(int id, int code) override;
  LRESULT OnNotify(LPARAM lparam) override;
  void OnClosed() override;

  std::vector<ColumnChoice> choices_;
  std::size_t fixed_;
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
