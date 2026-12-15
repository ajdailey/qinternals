#include "handle_filter.h"

#include <expected>
#include <memory>
#include <stop_token>
#include <string_view>
#include <utility>

#include "qi/native/text.h"

namespace qi::services::detail {

std::expected<HandleFilter, query::RegexError> HandleFilter::Make(
    const HandleQuery& query, std::shared_ptr<const query::CaseTable> fold) {
  HandleFilter filter(query);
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

bool HandleFilter::Selects(const HandleHolder& holder) const {
  if (query_.pid && *query_.pid != holder.pid) {
    return false;
  }
  if (!query_.process.empty() &&
      (holder.process.size() < query_.process.size() ||
       !native::EqualsIgnoringCase(holder.process.substr(0, query_.process.size()),
                                   query_.process))) {
    return false;
  }
  return query_.type.empty() || native::EqualsIgnoringCase(holder.type, query_.type);
}

bool HandleFilter::Matches(std::wstring_view text, const std::stop_token& stop) const {
  return regex_ ? regex_->Search(text, stop, workspace_)
                : native::ContainsIgnoringCase(text, query_.pattern);
}

bool HandleFilter::Shows(const FoundHandle& found, const std::stop_token& stop) const {
  if (found.name.empty()) {
    return query_.unnamed;
  }
  return query_.pattern.empty() || Matches(found.name, stop) ||
         (found.nt_name != found.name && Matches(found.nt_name, stop));
}

}  // namespace qi::services::detail
