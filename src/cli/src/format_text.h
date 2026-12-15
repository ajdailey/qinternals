#pragma once

#include <cstdint>
#include <format>
#include <string>

#include "qi/common/expected.h"

namespace qi::cli::detail {

// `pattern`, a string-table text, formatted with `arguments`; the pattern itself when it is not a
// format string.
template <typename... Arguments>
[[nodiscard]] std::wstring FormatText(const std::wstring& pattern, const Arguments&... arguments) {
  try {
    return std::vformat(pattern, std::make_wformat_args(arguments...));
  } catch (const std::format_error&) {
    return pattern;
  }
}

// The string-table text `id` of the running executable into `into`.
[[nodiscard]] Result<void> LoadText(std::uint16_t id, std::wstring& into);

}  // namespace qi::cli::detail
