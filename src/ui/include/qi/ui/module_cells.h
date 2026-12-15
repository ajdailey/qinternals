#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <array>
#include <cstddef>
#include <functional>
#include <string>

#include "qi/native/values.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/ui/process_cells.h"
#include "qi/ui/report_list.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {

// The words the module lists' cells use, loaded once from the string table. Each array is indexed
// by its enum; an entry for a value with no words (kUnknown, kNone, kNotListed) is empty.
struct ModuleCellWords {
  SizeWords sizes;
  std::array<std::wstring, snapshot::kModuleKindCount + 1> kinds;  // Then an image resource's.
  std::array<std::wstring, snapshot::kModuleArchitectureCount> architectures;
  std::array<std::wstring, snapshot::kRelocationCount> relocations;
  std::array<std::wstring, snapshot::kLoaderReasonCount> loader_reasons;  // kFailed's has {}.
  std::array<std::wstring, native::kLoadReasonCount> load_reasons;
  std::wstring pinned;          // snapshot::kPinnedLoadCount.
  std::wstring process_failed;  // {}: the error.
  std::wstring drivers_withheld;

  [[nodiscard]] static ModuleCellWords Load();
};

// The columns of the Modules tab and of the lower pane's Modules view.
using ModuleListColumn = ReportColumn<services::ModuleColumn>;
inline constexpr std::array<ModuleListColumn, 10> kModulesTabColumns{{
    {.column = services::ModuleColumn::kProcess,
     .title = IDS_HANDLE_COLUMN_PROCESS,
     .width = 160,
     .format = LVCFMT_LEFT},
    {.column = services::ModuleColumn::kPid,
     .title = IDS_HANDLE_COLUMN_PID,
     .width = 60,
     .format = LVCFMT_RIGHT},
    {.column = services::ModuleColumn::kBase,
     .title = IDS_MODULE_COLUMN_BASE,
     .width = 150,
     .format = LVCFMT_LEFT},
    {.column = services::ModuleColumn::kSize,
     .title = IDS_MODULE_COLUMN_SIZE,
     .width = 70,
     .format = LVCFMT_RIGHT},
    {.column = services::ModuleColumn::kKind,
     .title = IDS_MODULE_COLUMN_KIND,
     .width = 80,
     .format = LVCFMT_LEFT},
    {.column = services::ModuleColumn::kPath,
     .title = IDS_MODULE_COLUMN_PATH,
     .width = 460,
     .format = LVCFMT_LEFT},
    {.column = services::ModuleColumn::kArchitecture,
     .title = IDS_MODULE_COLUMN_ARCHITECTURE,
     .width = 90,
     .format = LVCFMT_LEFT},
    {.column = services::ModuleColumn::kRelocation,
     .title = IDS_MODULE_COLUMN_RELOCATION,
     .width = 80,
     .format = LVCFMT_LEFT},
    {.column = services::ModuleColumn::kLoadCount,
     .title = IDS_MODULE_COLUMN_LOAD_COUNT,
     .width = 90,
     .format = LVCFMT_LEFT},
    {.column = services::ModuleColumn::kLoadReason,
     .title = IDS_MODULE_COLUMN_LOAD_REASON,
     .width = 200,
     .format = LVCFMT_LEFT},
}};
inline constexpr std::size_t kModuleProcessColumns = 2;
// The tab's columns but for the process and its PID, which the pane's title names.
inline constexpr std::array<ModuleListColumn, kModulesTabColumns.size() - kModuleProcessColumns>
    kModulesPaneColumns = [] {
      std::array<ModuleListColumn, kModulesTabColumns.size() - kModuleProcessColumns> columns{};
      for (std::size_t i = 0; i < columns.size(); ++i) {
        columns.at(i) = kModulesTabColumns.at(i + kModuleProcessColumns);
      }
      return columns;
    }();

// The text of `row` in `column`: hexadecimal base; the drive or NT form of the path; a load count
// or load reason the row lacks holds the loader reason's words, as qi modules -v. A process whose
// modules could not be read shows why in the Path column and has no other cell. The load count of a
// module never unloaded is a word.
[[nodiscard]] std::wstring ModuleCellText(const services::FoundModule& row,
                                          services::ModuleColumn column, bool nt_paths,
                                          const ModuleCellWords& words);
// Why `row` lacks its modules or its loader fields, as its cells show it; empty when it lacks none.
[[nodiscard]] std::wstring ModuleReasonText(const services::FoundModule& row,
                                            const ModuleCellWords& words);
// The identity of `row`: the process, the base and the size.
[[nodiscard]] ListRowKey ModuleRowKey(const services::FoundModule& row) noexcept;

// Open File Location, which the window runs through ShellController.
struct FileLocationAction {
  std::function<bool()> enabled;
  std::function<void(const std::wstring& file)> open;
};
// The Module context menu at `screen`, owned by `owner`: Copy Path puts `path`, the Path cell, on
// the clipboard; `copy_enabled` and `location` enable the two, and controllers::CommandsOf disables
// what `row` lacks. Each runs as a UI task of `dispatcher`; the menu's loop runs nested in the
// caller's, untimed.
void ShowModuleMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen, bool copy_enabled,
                    const services::FoundModule& row, const std::wstring& path,
                    const FileLocationAction& location);

}  // namespace qi::ui
