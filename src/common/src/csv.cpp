#include "qi/common/csv.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace qi {
namespace {

// Ends a cell in a spreadsheet that splits at commas, semicolons or tabs. A comma is left out: a
// reader that splits there also reads the quotes around the field.
template <typename Char>
[[nodiscard]] bool EndsCell(Char c) noexcept {
  return c == ';' || c == '\t' || c == '\r' || c == '\n';
}

template <typename Char>
[[nodiscard]] bool NeedsQuotes(std::basic_string_view<Char> text) {
  bool needs = false;
  for (const Char c : text) {  // Without an early end: compilers make vector code of it.
    needs = needs || c == ',' || c == '"' || EndsCell(c);
  }
  return needs;
}

// Full-width =, +, - and @, which some spreadsheets read as the ASCII ones.
[[nodiscard]] bool StartsWithFullWidthSign(std::wstring_view text) noexcept {
  constexpr std::wstring_view kSigns = L"\xFF1D\xFF0B\xFF0D\xFF20";
  return kSigns.contains(text.front());
}

[[nodiscard]] bool StartsWithFullWidthSign(std::string_view text) noexcept {
  return text.starts_with("\xEF\xBC\x9D") || text.starts_with("\xEF\xBC\x8B") ||
         text.starts_with("\xEF\xBC\x8D") || text.starts_with("\xEF\xBC\xA0");
}

template <typename Char>
[[nodiscard]] bool StartsWithSign(std::basic_string_view<Char> text) noexcept {
  if (text.empty()) {
    return false;
  }
  const Char c = text.front();
  return c == '=' || c == '+' || c == '-' || c == '@' || StartsWithFullWidthSign(text);
}

// Whether the first character after the spaces is a sign.
template <typename Char>
[[nodiscard]] bool StartsAsFormula(std::basic_string_view<Char> text) noexcept {
  const std::size_t start = text.find_first_not_of(static_cast<Char>(' '));
  return start != std::basic_string_view<Char>::npos && StartsWithSign(text.substr(start));
}

template <typename Char>
void AppendField(std::basic_string_view<Char> text, std::basic_string<Char>& to) {
  const bool quoted = NeedsQuotes(text);
  if (!quoted && !StartsAsFormula(text)) {
    to += text;
    return;
  }
  if (quoted) {
    to.push_back('"');
  }
  if (!text.empty() && text.front() != ';' && EndsCell(text.front())) {
    to.push_back('\'');
  }
  bool cell_starts = true;  // Only quotes and spaces since the cell's start.
  for (std::size_t i = 0; i < text.size(); ++i) {
    const std::basic_string_view<Char> rest = text.substr(i);
    const Char c = rest.front();
    if (cell_starts && StartsWithSign(rest)) {
      to.push_back('\'');
    }
    cell_starts = EndsCell(c) || (cell_starts && (c == '"' || c == ' '));
    if (c == '"') {
      to.push_back('"');
    }
    to.push_back(c);
  }
  if (quoted) {
    to.push_back('"');
  }
}

}  // namespace

std::wstring CsvField(std::wstring_view text) {
  std::wstring field;
  AppendField(text, field);
  return field;
}

void AppendCsvField(std::string_view text, std::string& to) { AppendField(text, to); }

}  // namespace qi
