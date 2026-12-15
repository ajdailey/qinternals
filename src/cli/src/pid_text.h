#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace qi::cli::detail {

// A PID when `text` is all decimal digits and fits; a -p value of anything else is a prefix of the
// process name.
[[nodiscard]] std::optional<std::uint32_t> PidOf(const std::wstring& text);

}  // namespace qi::cli::detail
