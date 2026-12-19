#include "qi/ui/module_cells.h"

#include <windows.h>

#include <array>
#include <cstddef>
#include <format>
#include <span>
#include <string>
#include <vector>

#include "qi/controllers/modules_controller.h"
#include "qi/services/checked_file.h"
#include "qi/services/module_service.h"
#include "qi/services/verdict_text.h"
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
  words.verdict = LoadVerdicts();
  words.mapped_note = Text(IDS_ROW_MAPPED_FILE);
  words.signature_unchecked = Text(IDS_SIGNATURE_UNCHECKED);
  words.signature_checking = Text(IDS_SIGNATURE_CHECKING);
  words.signature_stopped = Text(IDS_SIGNATURE_STOPPED);
  return words;
}

std::wstring ModuleReasonText(const FoundModule& row, const ModuleCellWords& words) {
  if (row.drivers_withheld) {
    return words.drivers_withheld;
  }
  return row.failure.empty() ? LoaderReasonText(row.row, words)
                             : Filled(words.process_failed, row.failure);
}

std::wstring ModuleDescription(const FoundModule& row, const ModuleCellWords& words,
                               const std::wstring& signature) {
  std::wstring text;
  for (const std::wstring& part :
       {ModuleReasonText(row, words),
        row.mapped_file.empty() ? std::wstring() : Filled(words.mapped_note, row.mapped_file),
        signature}) {
    if (!part.empty()) {
      text.append(text.empty() ? L"" : L", ").append(part);
    }
  }
  return text;
}

std::wstring ModulePathOf(const FoundModule& row, bool nt_paths) {
  return nt_paths && !row.row.nt_path.empty() ? row.row.nt_path : row.path;
}

std::wstring ModuleCellText(const FoundModule& row, ModuleColumn column, bool nt_paths,
                            const ModuleCellWords& words, const enrich::FileFacts* checked) {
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
      return services::ModulePathText(row, nt_paths, words.verdict);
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
    case ModuleColumn::kVerified: {
      const enrich::FileFacts* const facts =
          checked != nullptr && checked->signature ? checked : row.facts.get();
      if (facts != nullptr && facts->signature) {
        return services::SignerText(*facts->signature, words.verdict);
      }
      return services::FileOf(row).empty() ? words.verdict.no_file : std::wstring();
    }
  }
  return {};
}

snapshot::FileRowKey FileKeyOf(const FoundModule& row) noexcept {
  return {.process = row.row.process, .base = row.row.base};
}

ListRowKey ModuleRowKey(const FoundModule& row) noexcept {
  return {.process = row.row.process, .id = row.row.base, .other = row.row.size};
}

void ShowModuleMenu(Win32Dispatcher& dispatcher, HWND owner, POINT screen, bool copy_enabled,
                    const FoundModule& row, const std::wstring& path,
                    const FileLocationAction& location, const VerifyAction& verify) {
  const controllers::ModuleRowCommands commands = controllers::CommandsOf(row);
  std::vector<ContextItem> items{{{.text = IDS_MENU_COPY_PATH,
                                   .enabled = copy_enabled && commands.copy_path,
                                   .task = L"Copy Path",
                                   .run = [&] { static_cast<void>(CopyText(owner, path)); }},
                                  {.text = IDS_MENU_OPEN_FILE_LOCATION,
                                   .enabled = commands.open_file_location && location.enabled(),
                                   .task = L"Open File Location",
                                   .run = [&] { location.open(row.file); }}}};
  if (commands.verify_signature) {
    items.push_back({.text = IDS_MENU_VERIFY_SIGNATURE,
                     .enabled = verify.enabled,
                     .task = L"Verify Signature",
                     .run = verify.run});
  }
  ShowContextMenu(dispatcher, owner, screen, items);
}

}  // namespace qi::ui
