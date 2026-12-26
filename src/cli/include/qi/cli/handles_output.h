#pragma once

#include <array>
#include <string>
#include <string_view>

#include "qi/common/csv.h"
#include "qi/common/expected.h"
#include "qi/names/handle_name.h"
#include "qi/query/regex_error.h"
#include "qi/services/handle_service.h"

namespace qi::cli {

// The words of the pattern refusals, by query::RegexProblem.
using RegexProblemTexts = std::array<std::wstring, query::kRegexProblemCount>;

// The words of qi handles' output, from qi.exe's string table (cli_resource_ids.h).
struct HandleTexts {
  std::wstring line;             // A row: {0} process, {1} PID, {2} type, {3} handle, {4} name.
  std::wstring csv_header;       // The CSV header line.
  std::wstring failed;           // {}: the error.
  std::wstring invalid_pattern;  // {0}: the problem, {1}: its character.
  // By names::NameReason, the first (kNone) empty; kFailed's has {} for the detail.
  std::array<std::wstring, names::kNameReasonCount> reasons;
  RegexProblemTexts problems;
};

// Every string of HandleTexts from the running executable; fails with the first that cannot be
// read.
[[nodiscard]] Result<HandleTexts> LoadHandleTexts();

// The name column: the drive form, the NT form with `nt_paths`, or the reason's words.
[[nodiscard]] std::wstring NameText(const services::FoundHandle& row, bool nt_paths,
                                    const HandleTexts& texts);
// A row as text, through HandleTexts::line.
[[nodiscard]] std::wstring FormatRow(const services::FoundHandle& row, bool nt_paths,
                                     const HandleTexts& texts);
// A row as CSV (CsvField): process, PID, handle, type, access, object, name; numbers in
// hexadecimal but the PID.
[[nodiscard]] std::wstring CsvRow(const services::FoundHandle& row, bool nt_paths,
                                  const HandleTexts& texts);
// A failed search as a line, through HandleTexts::failed.
[[nodiscard]] std::wstring SearchFailure(std::wstring_view error, const HandleTexts& texts);
// The refusal of a pattern as a line, through `invalid_pattern`: {0} the problem, {1} its
// character.
[[nodiscard]] std::wstring PatternRefusal(const query::RegexError& error,
                                          const std::wstring& invalid_pattern,
                                          const RegexProblemTexts& problems);
// The refusal of a pattern as a line, through HandleTexts::invalid_pattern.
[[nodiscard]] std::wstring PatternRefusal(const query::RegexError& error, const HandleTexts& texts);

}  // namespace qi::cli
