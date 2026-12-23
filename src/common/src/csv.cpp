#include "qi/common/csv.h"

#include <string>
#include <string_view>

namespace qi {
namespace {

template <typename Char>
[[nodiscard]] bool StartsAsFormula(std::basic_string_view<Char> text) {
  if (text.empty()) {
    return false;
  }
  const Char c = text.front();
  return c == '=' || c == '+' || c == '-' || c == '@' || c == '\t' || c == '\r';
}

template <typename Char>
[[nodiscard]] bool NeedsQuotes(std::basic_string_view<Char> text) {
  bool needs = false;
  for (const Char c : text) {  // Without an early end: compilers make vector code of it.
    needs = needs || c == ',' || c == '"' || c == '\r' || c == '\n';
  }
  return needs;
}

template <typename Char>
void AppendField(std::basic_string_view<Char> text, std::basic_string<Char>& to) {
  const bool quoted = NeedsQuotes(text);
  if (quoted) {
    to.push_back('"');
  }
  if (StartsAsFormula(text)) {
    to.push_back('\'');
  }
  if (!quoted) {
    to += text;
    return;
  }
  for (const Char c : text) {
    if (c == '"') {
      to.push_back('"');
    }
    to.push_back(c);
  }
  to.push_back('"');
}

}  // namespace

std::wstring CsvField(std::wstring_view text) {
  std::wstring field;
  AppendField(text, field);
  return field;
}

void AppendCsvField(std::string_view text, std::string& to) { AppendField(text, to); }

}  // namespace qi
