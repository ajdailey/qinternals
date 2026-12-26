#pragma once

#include <string>
#include <string_view>

namespace qi {

// `text` as one CSV field. A field that starts with =, +, -, @, a tab or a carriage return gets a
// leading ' so a spreadsheet does not read it as a formula (any process can name an object or a
// file =cmd|...). A field holding a comma, quote or line break is then quoted, quotes doubled.
[[nodiscard]] std::wstring CsvField(std::wstring_view text);
// Appends the same field of UTF-8 text to `to`.
void AppendCsvField(std::string_view text, std::string& to);

}  // namespace qi
