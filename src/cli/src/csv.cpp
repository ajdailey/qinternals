#include "qi/cli/csv.h"

#include <string>
#include <string_view>

namespace qi::cli {

std::wstring CsvField(std::wstring_view text) {
  std::wstring escaped;
  if (!text.empty() &&
      std::wstring_view(L"=+-@\t\r").find(text.front()) != std::wstring_view::npos) {
    escaped.push_back(L'\'');
  }
  escaped.append(text);
  if (escaped.find_first_of(L",\"\r\n") == std::wstring::npos) {
    return escaped;
  }
  std::wstring field(1, L'"');
  for (const wchar_t c : escaped) {
    if (c == L'"') {
      field.push_back(L'"');
    }
    field.push_back(c);
  }
  field.push_back(L'"');
  return field;
}

}  // namespace qi::cli
