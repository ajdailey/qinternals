#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <utility>

namespace qi::ui {

// String `id` from the running executable's string table (ui_resource_ids.h); "#<id>" when it
// is missing, so a missing string shows instead of an empty label. UiStringsTest loads every id.
[[nodiscard]] std::wstring Text(int id);

// `pattern` over one value already formatted; the pattern unchanged when it does not format.
[[nodiscard]] std::wstring Filled(const std::wstring& pattern, const std::wstring& value);

// Text(id) as a std::format pattern over `arguments`; the pattern unchanged when it does not
// format.
template <typename... Arguments>
[[nodiscard]] std::wstring Format(int id, const Arguments&... arguments) {
  std::wstring pattern = Text(id);
  try {
    return std::vformat(pattern, std::make_wformat_args(arguments...));
  } catch (const std::format_error&) {
    return pattern;
  }
}

}  // namespace qi::ui
