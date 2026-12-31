#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

#include "qi/cli/handles_output.h"
#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/services/module_service.h"
#include "qi/services/verdict_text.h"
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
  std::wstring views_failed;  // {}: the error.
  std::wstring views_incomplete;
  std::wstring views_none_named;
  std::wstring views_unnamed;  // {}: files.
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
  // The columns of a search with a check.
  std::wstring facts_line;  // {0} row, {1} verdict, {2} signer, {3} company, {4} description,
                            // {5} file version.
  std::wstring facts_csv_header;
  services::VerdictWords verdict;
};

// Every string of ModuleTexts from the running executable; fails with the first that cannot be
// read.
[[nodiscard]] Result<ModuleTexts> LoadModuleTexts();

// The kind column: an image-resource mapping has words of its own.
[[nodiscard]] std::wstring ModuleKindText(const snapshot::ModuleRow& row, const ModuleTexts& texts);
// A row as text, through ModuleTexts::line, with services::ModulePathText's path.
[[nodiscard]] std::wstring FormatModuleRow(const services::FoundModule& module, bool nt_paths,
                                           const ModuleTexts& texts);
// A row as CSV (CsvField): process, PID, base, size, kind, architecture, relocation, preferred
// base, loader lists, load count, load reason, path. Addresses and sizes in hexadecimal; a load
// count or load reason the row lacks holds the loader reason's words. The path is the row's alone.
[[nodiscard]] std::wstring ModuleCsvRow(const services::FoundModule& module, bool nt_paths,
                                        const ModuleTexts& texts);
// The verdict column of a search with a check: a row without a file says so.
[[nodiscard]] std::wstring ModuleVerdictText(const services::FoundModule& module,
                                             const ModuleTexts& texts);
// `line`, the row as FormatModuleRow gives it, with the facts of its file, through
// ModuleTexts::facts_line. A '|' in the line or in a fact is kHiddenMark: only the pattern's
// separate the fields.
[[nodiscard]] std::wstring WithModuleFacts(std::wstring_view line,
                                           const services::FoundModule& module,
                                           const ModuleTexts& texts);
// `line`, the row as ModuleCsvRow gives it, with the columns of ModuleTexts::facts_csv_header: the
// last is the mapped file where the path names another one, else empty.
[[nodiscard]] std::wstring WithModuleFactsCsv(std::wstring_view line,
                                              const services::FoundModule& module,
                                              const ModuleTexts& texts);
// A failed search as a line, through ModuleTexts::failed.
[[nodiscard]] std::wstring ModuleSearchFailure(std::wstring_view error, const ModuleTexts& texts);
// A process whose regions could not be read, through ModuleTexts::process_failed, or System's
// withheld driver list, through ModuleTexts::drivers_withheld.
[[nodiscard]] std::wstring ModuleProcessFailure(const services::ModuleFailure& failure,
                                                const ModuleTexts& texts);
// What the rows leave out of System's mapped files; empty when nothing.
[[nodiscard]] std::wstring SystemViewsLine(const services::SystemViewsNote& note,
                                           const ModuleTexts& texts);

}  // namespace qi::cli
