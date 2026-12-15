#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/query/regex.h"
#include "qi/services/handle_service.h"

namespace qi::services::detail {

// What Selects reads of a handle before it is named.
struct HandleHolder {
  std::uint32_t pid = 0;
  std::wstring_view process;  // The image name.
  std::wstring_view type;
};

// A HandleQuery's filters. Selects runs before a handle is named (process and type); Shows after
// (pattern and unnamed). The pattern is a substring compared without case (FindStringOrdinal) or
// a regular expression over the upper-case table, compiled once. One search's thread uses it.
class HandleFilter {
 public:
  // Fails with the regular expression's refusal.
  [[nodiscard]] static std::expected<HandleFilter, query::RegexError> Make(
      const HandleQuery& query, std::shared_ptr<const query::CaseTable> fold);

  [[nodiscard]] bool Selects(const HandleHolder& holder) const;
  [[nodiscard]] bool Shows(const FoundHandle& found, const std::stop_token& stop) const;

 private:
  explicit HandleFilter(HandleQuery query) : query_(std::move(query)) {}
  [[nodiscard]] bool Matches(std::wstring_view text, const std::stop_token& stop) const;

  HandleQuery query_;
  std::optional<query::Regex> regex_;
  // The regular expression's lists, reused for every name of the search (one thread).
  mutable query::Regex::Workspace workspace_;
};

}  // namespace qi::services::detail
