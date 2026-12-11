#include "qi/ui/column_dialogs.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <algorithm>
#include <bit>
#include <cstddef>
#include <string>
#include <vector>

#include "qi/snapshot/column_layout.h"
#include "qi/ui/check_list.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using snapshot::ProcessColumn;

constexpr int kListId = 400;
constexpr int kNameId = 401;
constexpr int kRenameId = 402;
constexpr int kDeleteId = 403;

// What a name box holds, as a set can have it.
[[nodiscard]] std::wstring NameIn(HWND edit) {
  const int length = GetWindowTextLengthW(edit);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  const int read = GetWindowTextW(edit, text.data(), length + 1);
  text.resize(static_cast<std::size_t>(std::max(read, 0)));
  return snapshot::CleanSetName(text);
}

void LimitName(HWND edit) {
  static_cast<void>(SendMessageW(edit, EM_LIMITTEXT, snapshot::kLongestSetName, 0));
}

void Place(HWND control, int left, int top, int width, int height) {
  static_cast<void>(MoveWindow(control, left, top, std::max(width, 0), std::max(height, 0), TRUE));
}

// Shows in `reason` why a column-set change was refused; nothing for kNone.
void ShowReason(HWND reason, snapshot::ColumnSetRefusal refusal) {
  std::wstring text;
  switch (refusal) {
    case snapshot::ColumnSetRefusal::kTooMany:
      text = Format(IDS_SET_TOO_MANY, snapshot::kMostColumnSets);
      break;
    case snapshot::ColumnSetRefusal::kNameTaken:
      text = Text(IDS_SET_NAME_TAKEN);
      break;
    case snapshot::ColumnSetRefusal::kNone:
      break;
  }
  static_cast<void>(SetWindowTextW(reason, text.c_str()));
}

// The list's one column as wide as its rows.
void FitColumn(HWND list) {
  RECT client{};
  static_cast<void>(GetClientRect(list, &client));
  static_cast<void>(ListView_SetColumnWidth(list, 0, client.right));
}

// Disables `button`, the focus moving on to `next` so that Tab keeps working.
void Enable(HWND button, bool enabled, HWND next) {
  if (!enabled && GetFocus() == button) {
    static_cast<void>(SetFocus(next));
  }
  static_cast<void>(EnableWindow(button, enabled ? TRUE : FALSE));
}

}  // namespace

void ColumnsDialog::OnCreate() {
  prompt_ = AddControl(L"STATIC", Text(IDS_COLUMNS_PROMPT), SS_LEFT | SS_NOPREFIX, -1);
  // The prompt before the list in the Tab order is the list's accessible name.
  list_ = AddControl(WC_LISTVIEWW, L"", kChoiceListStyle, kListId);
  ok_ = AddControl(L"BUTTON", Text(IDS_BUTTON_OK), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
  cancel_ = AddControl(L"BUTTON", Text(IDS_BUTTON_CANCEL), WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL);
  PrepareChoiceList(list_, true);
  AddChoiceColumn(list_, 0);
  for (const ProcessListColumn& column : kProcessColumns) {
    AddChoice(list_, Text(column.title));
    ListView_SetCheckState(list_, static_cast<int>(column.column),
                           layout_.Shows(column.column) ? TRUE : FALSE);
  }
  filled_ = true;
  ListView_SetItemState(list_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
  static_cast<void>(SetFocus(list_));
}

void ColumnsDialog::Layout(const RECT& client) {
  const Metrics& m = metrics();
  const int margin = 2 * m.gap;
  const int width = client.right - (2 * margin);
  Place(prompt_, margin, margin, width, m.text);
  const int top = margin + m.text + m.gap;
  const int buttons = LayoutButtons(client, {ok_, cancel_});
  Place(list_, margin, top, width, buttons - margin - top);
  FitColumn(list_);
}

bool ColumnsDialog::OnCommand(int id, int /*code*/) {
  if (id == IDOK && callbacks_.apply) {
    std::vector<ProcessColumn> chosen;
    for (const ProcessListColumn& column : kProcessColumns) {
      if (ListView_GetCheckState(list_, static_cast<int>(column.column)) != FALSE) {
        chosen.push_back(column.column);
      }
    }
    callbacks_.apply(layout_.WithShown(chosen));
  }
  return false;  // OK and Cancel close the dialog.
}

LRESULT ColumnsDialog::OnNotify(LPARAM lparam) {
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  if (header.hwndFrom == list_ && header.code == LVN_ITEMCHANGING && filled_) {
    const auto& change = *std::bit_cast<const NMLISTVIEW*>(lparam);
    const bool check = (change.uChanged & LVIF_STATE) != 0 &&
                       ((change.uNewState ^ change.uOldState) & LVIS_STATEIMAGEMASK) != 0;
    if (check && change.iItem == static_cast<int>(ProcessColumn::kName)) {
      return TRUE;  // The Process column stays.
    }
  }
  return 0;
}

void ColumnsDialog::OnClosed() {
  if (callbacks_.closed) {
    callbacks_.closed();
  }
}

void SaveColumnSetDialog::OnCreate() {
  label_ = AddControl(L"STATIC", Text(IDS_SET_NAME), SS_LEFT | SS_CENTERIMAGE, -1);
  name_ = AddControl(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, kNameId, WS_EX_CLIENTEDGE);
  reason_ = AddControl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, -1);
  ok_ = AddControl(L"BUTTON", Text(IDS_BUTTON_OK), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
  cancel_ = AddControl(L"BUTTON", Text(IDS_BUTTON_CANCEL), WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL);
  LimitName(name_);
  static_cast<void>(EnableWindow(ok_, FALSE));
  static_cast<void>(SetFocus(name_));
}

void SaveColumnSetDialog::Layout(const RECT& client) {
  const Metrics& m = metrics();
  const int margin = 2 * m.gap;
  const int label = 4 * m.text;
  Place(label_, margin, margin, label, m.row);
  const int width = client.right - (2 * margin);
  Place(name_, margin + label, margin, width - label, m.row);
  // Two lines: the longest reason wraps.
  Place(reason_, margin, margin + m.row + m.gap, width, 2 * m.text);
  static_cast<void>(LayoutButtons(client, {ok_, cancel_}));
}

bool SaveColumnSetDialog::OnCommand(int id, int code) {
  if (id == kNameId && code == EN_CHANGE) {
    Enable(ok_, !NameIn(name_).empty(), name_);
    ShowReason(reason_, snapshot::ColumnSetRefusal::kNone);
    return true;
  }
  if (id == IDOK) {
    const std::wstring name = NameIn(name_);
    if (name.empty()) {
      return true;  // Enter without a name.
    }
    const auto refusal =
        callbacks_.apply ? callbacks_.apply(name) : snapshot::ColumnSetRefusal::kNone;
    if (refusal != snapshot::ColumnSetRefusal::kNone) {
      ShowReason(reason_, refusal);
      static_cast<void>(SetFocus(name_));
      return true;
    }
  }
  return false;
}

void SaveColumnSetDialog::OnClosed() {
  if (callbacks_.closed) {
    callbacks_.closed();
  }
}

void ColumnSetsDialog::OnCreate() {
  list_ = AddControl(WC_LISTVIEWW, Text(IDS_ORGANIZE_LIST), kChoiceListStyle, kListId);
  label_ = AddControl(L"STATIC", Text(IDS_SET_NAME), SS_LEFT | SS_CENTERIMAGE, -1);
  name_ = AddControl(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, kNameId, WS_EX_CLIENTEDGE);
  reason_ = AddControl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, -1);
  rename_ = AddControl(L"BUTTON", Text(IDS_BUTTON_RENAME), WS_TABSTOP | BS_PUSHBUTTON, kRenameId);
  delete_ = AddControl(L"BUTTON", Text(IDS_BUTTON_DELETE), WS_TABSTOP | BS_PUSHBUTTON, kDeleteId);
  close_ = AddControl(L"BUTTON", Text(IDS_BUTTON_CLOSE), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
  LimitName(name_);
  PrepareChoiceList(list_, false);
  AddChoiceColumn(list_, 0);
  Fill(0);
  static_cast<void>(SetFocus(list_));
}

void ColumnSetsDialog::Layout(const RECT& client) {
  const Metrics& m = metrics();
  const int margin = 2 * m.gap;
  const int width = client.right - (2 * margin);
  const int label = 4 * m.text;
  const int buttons = LayoutButtons(client, {rename_, delete_, close_});
  const int reason_top = buttons - m.gap - m.text;
  const int name_top = reason_top - m.gap - m.row;
  Place(label_, margin, name_top, label, m.row);
  Place(name_, margin + label, name_top, width - label, m.row);
  Place(reason_, margin, reason_top, width, m.text);
  Place(list_, margin, margin, width, name_top - m.gap - margin);
  FitColumn(list_);
}

void ColumnSetsDialog::Show(const snapshot::ColumnSets& sets) {
  if (list_ == nullptr || sets == sets_) {
    return;
  }
  const int selected = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
  sets_ = sets;
  Fill(selected);
}

void ColumnSetsDialog::Fill(int selected) {
  static_cast<void>(ListView_DeleteAllItems(list_));
  for (const snapshot::NamedColumns& set : sets_) {
    AddChoice(list_, set.name);
  }
  const int last = static_cast<int>(sets_.size()) - 1;
  if (last >= 0) {
    ListView_SetItemState(list_, std::clamp(selected, 0, last), LVIS_SELECTED | LVIS_FOCUSED,
                          LVIS_SELECTED | LVIS_FOCUSED);
  }
  static_cast<void>(SetWindowTextW(name_, Selected().c_str()));
  UpdateButtons();
}

std::wstring ColumnSetsDialog::Selected() const {
  const int row = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
  return row >= 0 && static_cast<std::size_t>(row) < sets_.size()
             ? sets_.at(static_cast<std::size_t>(row)).name
             : std::wstring();
}

bool ColumnSetsDialog::CanRename() const {
  const std::wstring selected = Selected();
  const std::wstring name = NameIn(name_);
  return !selected.empty() && !name.empty() && name != selected;
}

void ColumnSetsDialog::Rename() {
  // After the callback, whose Show empties the reason with the box's new text.
  ShowReason(reason_, callbacks_.rename({.from = Selected(), .to = NameIn(name_)}));
}

void ColumnSetsDialog::UpdateButtons() {
  Enable(rename_, CanRename(), close_);
  Enable(delete_, !Selected().empty(), close_);
}

bool ColumnSetsDialog::OnCommand(int id, int code) {
  if (id == kNameId && code == EN_CHANGE) {
    if (rename_ != nullptr) {  // Null while the controls are created.
      UpdateButtons();
      ShowReason(reason_, snapshot::ColumnSetRefusal::kNone);
    }
    return true;
  }
  if (id == IDOK && GetFocus() == name_) {
    // Enter in the box. A press of Close takes the focus first.
    if (CanRename()) {
      Rename();
    }
    return true;
  }
  if (id == kRenameId) {
    Rename();
    return true;
  }
  if (id == kDeleteId) {
    callbacks_.remove(Selected());
    return true;
  }
  return false;
}

LRESULT ColumnSetsDialog::OnNotify(LPARAM lparam) {
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  if (header.hwndFrom == list_ && header.code == LVN_ITEMCHANGED && name_ != nullptr) {
    const auto& change = *std::bit_cast<const NMLISTVIEW*>(lparam);
    if (((change.uNewState & ~change.uOldState) & LVIS_SELECTED) != 0) {
      static_cast<void>(SetWindowTextW(name_, Selected().c_str()));
      UpdateButtons();
    }
  }
  return 0;
}

void ColumnSetsDialog::OnClosed() {
  if (callbacks_.closed) {
    callbacks_.closed();
  }
}

}  // namespace qi::ui
