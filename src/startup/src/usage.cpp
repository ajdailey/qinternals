#include "qi/startup/usage.h"

#include <format>
#include <string_view>

#include "qi/native/string_table.h"
#include "qi/startup/usage_resource_ids.h"

namespace qi::startup {
namespace {

// String `id` with `argument` in its field, if it has one.
[[nodiscard]] std::wstring Line(std::uint16_t id, std::wstring_view argument) {
  const Result<std::wstring> pattern = native::LoadResourceString(id);
  if (!pattern) {
    return L"cannot read a string resource: " + pattern.error().ToString();
  }
  try {
    return std::vformat(*pattern, std::make_wformat_args(argument));
  } catch (const std::format_error&) {
    return std::format(L"string resource {} is not a format string", id);
  }
}

}  // namespace

std::vector<std::wstring> UsageLines(const std::optional<log::UsageError>& error) {
  std::vector<std::wstring> lines;
  if (error) {
    switch (error->problem) {
      case log::UsageProblem::kUnknownArgument:
        lines.push_back(Line(IDS_UNKNOWN_ARGUMENT, error->argument));
        break;
      case log::UsageProblem::kMissingLevel:
        lines.push_back(Line(IDS_MISSING_LEVEL, {}));
        break;
      case log::UsageProblem::kUnknownLevel:
        lines.push_back(Line(IDS_UNKNOWN_LEVEL, error->argument));
        break;
      case log::UsageProblem::kMissingValue:
        lines.push_back(Line(IDS_MISSING_VALUE, error->argument));
        break;
      case log::UsageProblem::kNotOutput:
        lines.push_back(Line(IDS_NOT_OUTPUT, error->argument));
        break;
      case log::UsageProblem::kNotQic:
        lines.push_back(Line(IDS_NOT_QIC, error->argument));
        break;
      case log::UsageProblem::kNotWithLoad:
        lines.push_back(Line(IDS_NOT_WITH_LOAD, error->argument));
        break;
      case log::UsageProblem::kNotCsv:
        lines.push_back(Line(IDS_NOT_CSV, error->argument));
        break;
      case log::UsageProblem::kBadSeconds:
        lines.push_back(Line(IDS_BAD_SECONDS, error->argument));
        break;
    }
  }
  lines.push_back(Line(IDS_USAGE, {}));
  return lines;
}

}  // namespace qi::startup
