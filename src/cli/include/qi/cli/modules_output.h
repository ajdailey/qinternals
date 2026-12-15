#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

#include "qi/cli/handles_output.h"
#include "qi/common/expected.h"
#include "qi/native/values.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshot.h"

namespace qi::cli {

// The words of qi modules' output, from qi.exe's string table (cli_resource_ids.h). Each array is
// indexed by its enum; an entry for a value with no words (kUnknown, kNone, kNotListed) is empty.
struct ModuleTexts {
  std::wstring line;  // {0} process, {1} PID, {2} base, {3} size, {4} kind, {5} path.
  std::wstring csv_header;
  std::wstring failed;          // {}: the error.
  std::wstring process_failed;  // {0} process, {1} PID, {2} the error.
  // {0} process, {1} PID: System's driver list without administrator rights.
  std::wstring drivers_withheld;
  std::wstring invalid_pattern;
  RegexProblemTexts problems;
  // By snapshot::ModuleKind, then the image-resource mapping's words.
  std::array<std::wstring, snapshot::kModuleKindCount + 1> kinds;
  std::array<std::wstring, snapshot::kModuleArchitectureCount> architectures;
  std::array<std::wstring, snapshot::kRelocationCount> relocations;
  std::array<std::wstring, snapshot::kLoaderMembershipCount> lists;
  std::array<std::wstring, snapshot::kLoaderReasonCount> loader_reasons;  // kFailed's has {}.
  std::array<std::wstring, native::kLoadReasonCount> load_reasons;        // By native::LoadReason.
};

// Every string of ModuleTexts from the running executable; fails with the first that cannot be
// read.
[[nodiscard]] Result<ModuleTexts> LoadModuleTexts();

// The path column: the NT path with `nt_paths` where the row has one, else the drive form.
[[nodiscard]] std::wstring ModulePathText(const services::FoundModule& module, bool nt_paths);
// The kind column: an image-resource mapping has words of its own.
[[nodiscard]] std::wstring ModuleKindText(const snapshot::ModuleRow& row, const ModuleTexts& texts);
// A row as text, through ModuleTexts::line.
[[nodiscard]] std::wstring FormatModuleRow(const services::FoundModule& module, bool nt_paths,
                                           const ModuleTexts& texts);
// A row as CSV (CsvField): process, PID, base, size, kind, architecture, relocation, preferred
// base, loader lists, load count, load reason, path. Addresses and sizes in hexadecimal; a load
// count or load reason the row lacks holds the loader reason's words.
[[nodiscard]] std::wstring ModuleCsvRow(const services::FoundModule& module, bool nt_paths,
                                        const ModuleTexts& texts);
// A failed search as a line, through ModuleTexts::failed.
[[nodiscard]] std::wstring ModuleSearchFailure(std::wstring_view error, const ModuleTexts& texts);
// A process whose regions could not be read, through ModuleTexts::process_failed, or System's
// withheld driver list, through ModuleTexts::drivers_withheld.
[[nodiscard]] std::wstring ModuleProcessFailure(const services::ModuleFailure& failure,
                                                const ModuleTexts& texts);

}  // namespace qi::cli
