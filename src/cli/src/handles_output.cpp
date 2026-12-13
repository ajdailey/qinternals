#include "qi/cli/handles_output.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "qi/cli/cli_resource_ids.h"
#include "qi/native/string_table.h"

namespace qi::cli {
namespace {

// `pattern` formatted with `arguments`; the pattern itself when it is not a format string.
template <typename... Arguments>
[[nodiscard]] std::wstring Format(const std::wstring& pattern, const Arguments&... arguments) {
  try {
    return std::vformat(pattern, std::make_wformat_args(arguments...));
  } catch (const std::format_error&) {
    return pattern;
  }
}

}  // namespace

Result<HandleTexts> LoadHandleTexts() {
  HandleTexts texts;
  const auto load = [](std::uint16_t id, std::wstring& into) -> Result<void> {
    Result<std::wstring> text = native::LoadResourceString(id);
    if (!text) {
      return std::unexpected(text.error());
    }
    into = *std::move(text);
    return {};
  };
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
  return row.reason == names::NameReason::kFailed ? Format(words, row.detail) : words;
}

std::wstring FormatRow(const services::FoundHandle& row, bool nt_paths, const HandleTexts& texts) {
  const std::wstring name = NameText(row, nt_paths, texts);
  return Format(texts.line, row.process_name, row.process.pid, row.type, row.handle, name);
}

std::wstring CsvField(std::wstring_view text) {
  if (text.find_first_of(L",\"\r\n") == std::wstring_view::npos) {
    return std::wstring(text);
  }
  std::wstring field(1, L'"');
  for (const wchar_t c : text) {
    if (c == L'"') {
      field.push_back(L'"');
    }
    field.push_back(c);
  }
  field.push_back(L'"');
  return field;
}

std::wstring CsvRow(const services::FoundHandle& row, bool nt_paths, const HandleTexts& texts) {
  return std::format(L"{},{},0x{:X},{},0x{:08X},0x{:X},{}", CsvField(row.process_name),
                     row.process.pid, row.handle, CsvField(row.type), row.access, row.object,
                     CsvField(NameText(row, nt_paths, texts)));
}

std::wstring SearchFailure(std::wstring_view error, const HandleTexts& texts) {
  return Format(texts.failed, error);
}

std::wstring PatternRefusal(const query::RegexError& error, const HandleTexts& texts) {
  const std::wstring& problem = texts.problems.at(static_cast<std::size_t>(error.problem));
  const std::size_t character = error.offset + 1;
  return Format(texts.invalid_pattern, problem, character);
}

}  // namespace qi::cli
