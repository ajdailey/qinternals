#include "qi/cli/handles_output.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "format_text.h"
#include "qi/cli/cli_resource_ids.h"
#include "qi/common/csv.h"

namespace qi::cli {
using detail::FormatText;

Result<HandleTexts> LoadHandleTexts() {
  HandleTexts texts;
  const auto load = &detail::LoadText;
  Result<void> loaded =
      load(IDS_HANDLES_LINE, texts.line)
          .and_then([&] { return load(IDS_HANDLES_CSV_HEADER, texts.csv_header); })
          .and_then([&] { return load(IDS_HANDLES_FAILED, texts.failed); })
          .and_then([&] { return load(IDS_PATTERN_INVALID, texts.invalid_pattern); });
  for (std::size_t i = 1; loaded && i < texts.reasons.size(); ++i) {
    loaded = load(static_cast<std::uint16_t>(IDS_REASON_PENDING_IO + i - 1), texts.reasons.at(i));
  }
  for (std::size_t i = 0; loaded && i < texts.problems.size(); ++i) {
    loaded = load(static_cast<std::uint16_t>(IDS_PATTERN_PARENTHESIS + i), texts.problems.at(i));
  }
  if (!loaded) {
    return std::unexpected(loaded.error());
  }
  return texts;
}

std::wstring NameText(const services::FoundHandle& row, bool nt_paths, const HandleTexts& texts) {
  if (row.reason == names::NameReason::kNone) {
    return nt_paths ? row.nt_name : row.name;
  }
  const std::wstring& words = texts.reasons.at(static_cast<std::size_t>(row.reason));
  return row.reason == names::NameReason::kFailed ? FormatText(words, row.detail) : words;
}

std::wstring FormatRow(const services::FoundHandle& row, bool nt_paths, const HandleTexts& texts) {
  const std::wstring name = NameText(row, nt_paths, texts);
  return FormatText(texts.line, row.process_name, row.process.pid, row.type, row.handle, name);
}

std::wstring CsvRow(const services::FoundHandle& row, bool nt_paths, const HandleTexts& texts) {
  return std::format(L"{},{},0x{:X},{},0x{:08X},0x{:X},{}", CsvField(row.process_name),
                     row.process.pid, row.handle, CsvField(row.type), row.access, row.object,
                     CsvField(NameText(row, nt_paths, texts)));
}

std::wstring SearchFailure(std::wstring_view error, const HandleTexts& texts) {
  return FormatText(texts.failed, error);
}

std::wstring PatternRefusal(const query::RegexError& error, const std::wstring& invalid_pattern,
                            const RegexProblemTexts& problems) {
  const std::wstring& problem = problems.at(static_cast<std::size_t>(error.problem));
  const std::size_t character = error.offset + 1;
  return FormatText(invalid_pattern, problem, character);
}

std::wstring PatternRefusal(const query::RegexError& error, const HandleTexts& texts) {
  return PatternRefusal(error, texts.invalid_pattern, texts.problems);
}

}  // namespace qi::cli
