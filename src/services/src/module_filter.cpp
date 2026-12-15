#include "module_filter.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/native/text.h"
#include "qi/snapshot/module_snapshot.h"

namespace qi::services::detail {

std::expected<ModuleFilter, query::RegexError> ModuleFilter::Make(
    const ModuleQuery& query, std::shared_ptr<const query::CaseTable> fold) {
  ModuleFilter filter(query);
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
  const snapshot::ModuleRow& row = found.row;
  if ((!mapped_views_ && (row.kind == snapshot::ModuleKind::kMapped || row.image_resource)) ||
      (relocated_only_ && row.relocation != snapshot::Relocation::kForced)) {
    return false;
  }
  return pattern_.empty() || Matches(found.path, stop) ||
         (row.nt_path != found.path && Matches(row.nt_path, stop));
}

std::wstring ShownPath(const snapshot::ModuleRow& row, const std::wstring& mapped) {
  if (row.lists == snapshot::LoaderMembership::kWow64 ||
      row.lists == snapshot::LoaderMembership::kBoth) {
    if (std::wstring file = ShellPath(mapped); !file.empty()) {
      return file;
    }
  }
  return row.loader_path.empty() ? mapped : row.loader_path;
}

std::wstring ShellPath(std::wstring_view path) {
  constexpr std::wstring_view kLongPrefix = L"\\\\?\\";
  constexpr std::wstring_view kUnc = L"UNC\\";
  constexpr std::wstring_view kShare = L"\\\\";
  const bool prefixed = path.starts_with(kLongPrefix);
  const std::wstring_view rest = prefixed ? path.substr(kLongPrefix.size()) : path;
  const auto letter = [](wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
  };
  // The shell drops a dot or a space that ends a component, which then names another file.
  for (std::size_t end = rest.find(L'\\');; end = rest.find(L'\\', end + 1)) {
    const std::size_t last = std::min(end, rest.size());
    if (last > 0 && (rest.at(last - 1) == L'.' || rest.at(last - 1) == L' ')) {
      return {};
    }
    if (end == std::wstring_view::npos) {
      break;
    }
  }
  if (rest.size() > 3 && letter(rest.at(0)) && rest.substr(1, 2) == L":\\") {
    return std::wstring(rest);
  }
  std::wstring share(path);
  if (prefixed) {
    if (!native::EqualsIgnoringCase(rest.substr(0, kUnc.size()), kUnc)) {
      return {};
    }
    share = std::wstring(kShare).append(rest.substr(kUnc.size()));
  }
  // \\.\ names a device; \\;Z:... is a redirector's connection, not a server.
  return share.starts_with(kShare) && share.size() > 2 && share.at(2) != L'.' && share.at(2) != L';'
             ? share
             : std::wstring();
}

}  // namespace qi::services::detail
