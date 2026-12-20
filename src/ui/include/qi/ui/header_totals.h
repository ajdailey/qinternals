#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include "qi/controllers/processes_controller.h"
#include "qi/ui/header_text.h"
#include "qi/ui/list_columns.h"

namespace qi::ui {

// Gives each shown column of `list` that has a total its HeaderTotalText. Sets an item only when
// its text differs, so an unchanged header does not repaint. UI thread only.
void ShowHeaderTotals(HWND list, const ListColumns& columns,
                      const controllers::ProcessesState& state, const HeaderWords& words);

}  // namespace qi::ui
