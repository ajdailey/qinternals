#pragma once

#include <optional>
#include <string>
#include <vector>

#include "qi/log/command_line.h"

namespace qi::startup {

// The lines a refused command line prints: the refusal, when there is one, then the usage line,
// from the running executable's string table (usage_resource_ids.h). A string that cannot be read
// or formatted becomes a line naming the error.
[[nodiscard]] std::vector<std::wstring> UsageLines(const std::optional<log::UsageError>& error);

}  // namespace qi::startup
