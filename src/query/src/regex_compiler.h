#pragma once

#include <expected>
#include <memory>
#include <string_view>

#include "qi/query/regex.h"

namespace qi::query {

// Regex::Compile's work, after the case table's size is checked.
[[nodiscard]] std::expected<Regex, RegexError> CompilePattern(
    std::wstring_view pattern, std::shared_ptr<const CaseTable> fold);

}  // namespace qi::query
