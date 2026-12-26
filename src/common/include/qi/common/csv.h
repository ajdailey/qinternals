#pragma once

#include <string>
#include <string_view>

namespace qi {

// `text` as one CSV field, which a spreadsheet does not read as a formula (any process can name an
// object or a file =cmd|...), whether it splits at commas, semicolons or tabs:
// - a ' goes before =, +, -, @ and their full-width forms where a cell of such a spreadsheet can
//   start: at the start of the field and after a semicolon, tab or line break in it, with quotes
//   and spaces between;
// - a ' goes before a tab or line break that starts the field;
// - a field holding a comma, semicolon, tab, quote or line break is quoted, quotes doubled.
[[nodiscard]] std::wstring CsvField(std::wstring_view text);
// Appends the same field of UTF-8 text to `to`.
void AppendCsvField(std::string_view text, std::string& to);

}  // namespace qi
