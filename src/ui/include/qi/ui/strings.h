#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "qi/common/visible_text.h"

namespace qi::ui {

// String `id` from the running executable's string table (ui_resource_ids.h); "#<id>" when it
// is missing, so a missing string shows instead of an empty label. UiStringsTest loads every id.
[[nodiscard]] std::wstring Text(int id);

// `pattern` over one value already formatted; the pattern unchanged when it does not format.
[[nodiscard]] std::wstring Filled(const std::wstring& pattern, const std::wstring& value);

namespace detail {

// A text argument with its hidden characters as marks; any other argument as it is.
template <typename Argument>
[[nodiscard]] auto Shown(const Argument& argument) {
  if constexpr (std::is_convertible_v<const Argument&, std::wstring_view>) {
    return VisibleText(std::wstring(std::wstring_view(argument)));
  } else {
    return argument;
  }
}

[[nodiscard]] inline std::wstring FormatShown(const std::wstring& pattern,
                                              const auto&... arguments) {
  try {
    return std::vformat(pattern, std::make_wformat_args(arguments...));
  } catch (const std::format_error&) {
    return pattern;
  }
}

}  // namespace detail

// Text(id) as a std::format pattern over `arguments`, for a window: a name or an error text among
// them shows its hidden characters as marks (VisibleText). The pattern unchanged when it does not
// format.
template <typename... Arguments>
[[nodiscard]] std::wstring Format(int id, const Arguments&... arguments) {
  return detail::FormatShown(Text(id), detail::Shown(arguments)...);
}

}  // namespace qi::ui
