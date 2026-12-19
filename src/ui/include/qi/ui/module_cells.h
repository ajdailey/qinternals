#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <array>
#include <cstddef>
#include <functional>
#include <string>

#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/services/module_service.h"
#include "qi/services/verdict_text.h"
#include "qi/snapshot/file_facts_map.h"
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
  services::VerdictWords verdict;
  std::wstring mapped_note;  // {}: the mapped file.
  // Why Verified is empty: no check asked, the check runs, or it was stopped.
  std::wstring signature_unchecked;
  std::wstring signature_checking;
  std::wstring signature_stopped;

  [[nodiscard]] static ModuleCellWords Load();
};

// The columns of the Modules tab and of the lower pane's Modules view.
using ModuleListColumn = ReportColumn<services::ModuleColumn>;
inline constexpr std::array<ModuleListColumn, 11> kModulesTabColumns{{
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
    {.column = services::ModuleColumn::kVerified,
     .title = IDS_MODULE_COLUMN_VERIFIED,
     .width = 240,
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
// The tab's columns but for the process and its PID, which the pane's title names; Verified is the
// last, so the pane can leave it out.
inline constexpr std::array<ModuleListColumn, kModulesTabColumns.size() - kModuleProcessColumns>
    kModulesPaneColumns = [] {
      std::array<ModuleListColumn, kModulesTabColumns.size() - kModuleProcessColumns> columns{};
      std::size_t next = 0;
      for (std::size_t i = kModuleProcessColumns; i < kModulesTabColumns.size(); ++i) {
        const ModuleListColumn& column = kModulesTabColumns.at(i);
        columns.at(column.column == services::ModuleColumn::kVerified ? columns.size() - 1
                                                                      : next++) = column;
      }
      return columns;
    }();

// The text of `row` in `column`: hexadecimal base; services::ModulePathText's path; a load count
// or load reason the row lacks holds the loader reason's words, as qi modules -v. A process whose
// modules could not be read shows why in the Path column and has no other cell. The load count of a
// module never unloaded is a word. The Verified column shows the signature in `checked`, what
// Verify Signature or a lazy check found, before the facts of the search, and is blank for a file
// not checked.
[[nodiscard]] std::wstring ModuleCellText(const services::FoundModule& row,
                                          services::ModuleColumn column, bool nt_paths,
                                          const ModuleCellWords& words,
                                          const enrich::FileFacts* checked = nullptr);
// The path alone, in the form the cell shows: what Copy Path copies.
[[nodiscard]] std::wstring ModulePathOf(const services::FoundModule& row, bool nt_paths);
// Why `row` lacks its modules or its loader fields, as its cells show it; empty when it lacks none.
[[nodiscard]] std::wstring ModuleReasonText(const services::FoundModule& row,
                                            const ModuleCellWords& words);
// The row's description: ModuleReasonText, the mapped file when the path is another one, and
// `signature`, why Verified is empty.
[[nodiscard]] std::wstring ModuleDescription(const services::FoundModule& row,
                                             const ModuleCellWords& words,
                                             const std::wstring& signature);
// `row` in a map of checked files.
[[nodiscard]] snapshot::FileRowKey FileKeyOf(const services::FoundModule& row) noexcept;
// The identity of `row`: the process, the base and the size.
[[nodiscard]] ListRowKey ModuleRowKey(const services::FoundModule& row) noexcept;

// Open File Location, which the window runs through ShellController.
struct FileLocationAction {
  std::function<bool()> enabled;
  std::function<void(const std::wstring& file)> open;
};
// Verify Signature of the menu's row, which its view runs through its controller.
struct VerifyAction {
  bool enabled = false;
  std::function<void()> run;
};
// The Module context menu at `screen`, owned by `owner`: Copy Path puts `path` on the clipboard;
// `copy_enabled`, `location` and `verify` enable the three. controllers::CommandsOf disables the
// first two for what `row` lacks, and leaves Verify Signature out of a row without a file. Each
// runs as a UI task of `dispatcher`; the menu's loop runs nested in the caller's, untimed.
void ShowModuleMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen, bool copy_enabled,
                    const services::FoundModule& row, const std::wstring& path,
                    const FileLocationAction& location, const VerifyAction& verify);

}  // namespace qi::ui
