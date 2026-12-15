#include "qi/ui/module_cells.h"

#include <windows.h>

#include <array>
#include <cstddef>
#include <format>
#include <span>
#include <string>

#include "qi/controllers/modules_controller.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/ui/dialog.h"
#include "qi/ui/report_list.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui {
namespace {

using services::FoundModule;
using services::ModuleColumn;
using snapshot::LoaderReason;

// Loads `texts` from index `from` on, from consecutive ids starting at `first`.
void LoadRun(int first, std::span<std::wstring> texts, std::size_t from) {
  for (std::wstring& text : texts.subspan(from)) {
    text = Text(first++);
  }
}

template <typename Enum, std::size_t N>
[[nodiscard]] const std::wstring& Word(const std::array<std::wstring, N>& words, Enum value) {
  return words.at(static_cast<std::size_t>(value));
}

// Why the loader fields are empty; empty when they were read.
[[nodiscard]] std::wstring LoaderReasonText(const snapshot::ModuleRow& row,
                                            const ModuleCellWords& words) {
  const std::wstring& word = Word(words.loader_reasons, row.loader_reason);
  return row.loader_reason == LoaderReason::kFailed ? Filled(word, row.loader_detail) : word;
}

}  // namespace

ModuleCellWords ModuleCellWords::Load() {
  ModuleCellWords words;
  words.sizes = SizeWords::Load();
  LoadRun(IDS_MODULE_KIND_IMAGE, words.kinds, 0);
  LoadRun(IDS_MODULE_ARCH_X86, words.architectures, 1);
  LoadRun(IDS_MODULE_RELOCATION_NONE, words.relocations, 1);
  LoadRun(IDS_MODULE_LOADER_PROTECTED, words.loader_reasons,
          static_cast<std::size_t>(LoaderReason::kProtected));
  LoadRun(IDS_MODULE_LOAD_STATIC_DEPENDENCY, words.load_reasons, 0);
  words.pinned = Text(IDS_MODULE_PINNED);
  words.process_failed = Text(IDS_MODULES_PROCESS_FAILED);
  words.drivers_withheld = Text(IDS_MODULES_DRIVERS_WITHHELD);
  return words;
}

std::wstring ModuleReasonText(const FoundModule& row, const ModuleCellWords& words) {
  if (row.drivers_withheld) {
    return words.drivers_withheld;
  }
  return row.failure.empty() ? LoaderReasonText(row.row, words)
                             : Filled(words.process_failed, row.failure);
}

std::wstring ModuleCellText(const FoundModule& row, ModuleColumn column, bool nt_paths,
                            const ModuleCellWords& words) {
  const snapshot::ModuleRow& module = row.row;
  if (column == ModuleColumn::kProcess) {
    return row.process_name;
  }
  if (column == ModuleColumn::kPid) {
    return std::to_wstring(module.process.pid);
  }
  if (!row.failure.empty()) {
    return column == ModuleColumn::kPath ? ModuleReasonText(row, words) : std::wstring();
  }
  switch (column) {
    case ModuleColumn::kProcess:
    case ModuleColumn::kPid:
      break;
    case ModuleColumn::kBase:
      return std::format(L"0x{:016X}", module.base);
    case ModuleColumn::kSize:
      return SizeText(module.size, words.sizes);
    case ModuleColumn::kKind:
      return module.image_resource ? words.kinds.back() : Word(words.kinds, module.kind);
    case ModuleColumn::kPath:
      return nt_paths && !module.nt_path.empty() ? module.nt_path : row.path;
    case ModuleColumn::kArchitecture:
      return Word(words.architectures, module.architecture);
    case ModuleColumn::kRelocation:
      return Word(words.relocations, module.relocation);
    case ModuleColumn::kLoadCount:
      if (module.load_count == snapshot::kPinnedLoadCount) {
        return words.pinned;
      }
      return module.load_count ? std::to_wstring(*module.load_count)
                               : LoaderReasonText(module, words);
    case ModuleColumn::kLoadReason:
      return module.load_reason ? Word(words.load_reasons, *module.load_reason)
                                : LoaderReasonText(module, words);
  }
  return {};
}

ListRowKey ModuleRowKey(const FoundModule& row) noexcept {
  return {.process = row.row.process, .id = row.row.base, .other = row.row.size};
}

void ShowModuleMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen, bool copy_enabled,
                    const FoundModule& row, const std::wstring& path,
                    const FileLocationAction& location) {
  const controllers::ModuleRowCommands commands = controllers::CommandsOf(row);
  const std::array<ContextItem, 2> items{
      {{.text = IDS_MENU_COPY_PATH,
        .enabled = copy_enabled && commands.copy_path,
        .task = L"Copy Path",
        .run = [&] { static_cast<void>(CopyText(owner, path)); }},
       {.text = IDS_MENU_OPEN_FILE_LOCATION,
        .enabled = commands.open_file_location && location.enabled(),
        .task = L"Open File Location",
        .run = [&] { location.open(row.file); }}}};
  ShowContextMenu(dispatcher, owner, screen, items);
}

}  // namespace qi::ui
