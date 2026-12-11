#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <string>

namespace qi::ui {

// The style of a dialog's list of choices: one column of rows, one selected.
inline constexpr DWORD kChoiceListStyle =
    WS_TABSTOP | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL | LVS_SHOWSELALWAYS;

// Gives `list` full-row selection and, with `checks`, a check box per row: a list's check box takes
// the theme's text color, which a dark BS_AUTOCHECKBOX does not.
void PrepareChoiceList(HWND list, bool checks);
// Appends a column `width` pixels wide.
void AddChoiceColumn(HWND list, int width);
// Appends a row with `text` in its first column.
void AddChoice(HWND list, const std::wstring& text);

}  // namespace qi::ui
