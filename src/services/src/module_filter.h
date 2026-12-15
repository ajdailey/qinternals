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

// A ModuleQuery's row filters: Mapped views, Relocated only, and the pattern, a substring compared
// without case (FindStringOrdinal) or a regular expression over the upper-case table, compiled
// once, against a row's drive-form path and its NT path. One search's thread uses it.
class ModuleFilter {
 public:
  // Fails with the regular expression's refusal.
  [[nodiscard]] static std::expected<ModuleFilter, query::RegexError> Make(
      const ModuleQuery& query, std::shared_ptr<const query::CaseTable> fold);

  [[nodiscard]] bool Shows(const FoundModule& found, const std::stop_token& stop) const;
  // Whether the rows include the failed processes (ModuleQuery::failed_processes).
  [[nodiscard]] bool ShowsFailures() const noexcept {
    return failed_processes_ && pattern_.empty() && !relocated_only_;
  }

 private:
  explicit ModuleFilter(const ModuleQuery& query)
      : pattern_(query.pattern),
        mapped_views_(query.mapped_views),
        relocated_only_(query.relocated_only),
        failed_processes_(query.failed_processes) {}
  [[nodiscard]] bool Matches(std::wstring_view text, const std::stop_token& stop) const;

  std::wstring pattern_;
  bool mapped_views_;
  bool relocated_only_;
  bool failed_processes_;
  std::optional<query::Regex> regex_;
  // The regular expression's lists, reused for every row of the search.
  mutable query::Regex::Workspace workspace_;
};

// The path a row shows and the pattern matches besides the NT path: the loader path, or `mapped`,
// the display form of the mapped NT path, where there is none. An image in the WOW64 loader list
// shows the mapped file's drive or UNC path: its loader path can name System32 for a file in
// SysWOW64.
[[nodiscard]] std::wstring ShownPath(const snapshot::ModuleRow& row, const std::wstring& mapped);

// `path` as the shell takes it: a drive or UNC path, a \\?\ prefix on one dropped; empty for any
// other form (an NT device, a volume name, a relative path) and for
// a component ending in a dot or a space, which the shell would drop.
[[nodiscard]] std::wstring ShellPath(std::wstring_view path);

}  // namespace qi::services::detail
