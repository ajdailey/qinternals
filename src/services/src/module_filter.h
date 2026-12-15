#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/query/regex.h"
#include "qi/services/module_service.h"

namespace qi::services::detail {

// A ModuleQuery's pattern: a substring compared without case (FindStringOrdinal) or a regular
// expression over the upper-case table, compiled once, against a row's drive-form path and its NT
// path. One search's thread uses it.
class ModuleFilter {
 public:
  // Fails with the regular expression's refusal.
  [[nodiscard]] static std::expected<ModuleFilter, query::RegexError> Make(
      const ModuleQuery& query, std::shared_ptr<const query::CaseTable> fold);

  [[nodiscard]] bool Shows(const FoundModule& found, const std::stop_token& stop) const;

 private:
  explicit ModuleFilter(std::wstring pattern) : pattern_(std::move(pattern)) {}
  [[nodiscard]] bool Matches(std::wstring_view text, const std::stop_token& stop) const;

  std::wstring pattern_;
  std::optional<query::Regex> regex_;
  // The regular expression's lists, reused for every row of the search.
  mutable query::Regex::Workspace workspace_;
};

}  // namespace qi::services::detail
