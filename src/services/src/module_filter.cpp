#include "module_filter.h"

#include <expected>
#include <memory>
#include <stop_token>
#include <string_view>
#include <utility>

#include "qi/native/text.h"

namespace qi::services::detail {

std::expected<ModuleFilter, query::RegexError> ModuleFilter::Make(
    const ModuleQuery& query, std::shared_ptr<const query::CaseTable> fold) {
  ModuleFilter filter(query.pattern);
  if (query.regex && !query.pattern.empty()) {
    std::expected<query::Regex, query::RegexError> regex =
        query::Regex::Compile(query.pattern, std::move(fold));
    if (!regex) {
      return std::unexpected(regex.error());
    }
    filter.regex_ = *std::move(regex);
  }
  return filter;
}

bool ModuleFilter::Matches(std::wstring_view text, const std::stop_token& stop) const {
  return regex_ ? regex_->Search(text, stop, workspace_)
                : native::ContainsIgnoringCase(text, pattern_);
}

bool ModuleFilter::Shows(const FoundModule& found, const std::stop_token& stop) const {
  return pattern_.empty() || Matches(found.path, stop) ||
         (found.row.nt_path != found.path && Matches(found.row.nt_path, stop));
}

}  // namespace qi::services::detail
