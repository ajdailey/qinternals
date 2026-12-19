#include "mapped_name.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "module_checks.h"
#include "qi/common/expected.h"
#include "qi/native/files.h"
#include "qi/native/text.h"
#include "qi/paths/share.h"
#include "qi/services/checked_file.h"

namespace qi::services::detail {
namespace {

// The server, share and path of an NT path on a share, after the redirector and its own folders
// (;Z:0000...); nullopt for another path.
[[nodiscard]] std::optional<std::wstring_view> RemotePart(std::wstring_view nt_path) {
  constexpr std::array<std::wstring_view, 3> kRedirectors{
      L"\\Device\\Mup\\", L"\\Device\\LanmanRedirector\\", L"\\??\\UNC\\"};
  const auto prefix = std::ranges::find_if(kRedirectors, [nt_path](std::wstring_view redirector) {
    return native::EqualsIgnoringCase(nt_path.substr(0, redirector.size()), redirector);
  });
  if (prefix == kRedirectors.end()) {
    return std::nullopt;
  }
  std::wstring_view rest = nt_path.substr(prefix->size());
  while (rest.starts_with(L';')) {
    const std::size_t end = rest.find(L'\\');
    if (end == std::wstring_view::npos) {
      return std::nullopt;
    }
    rest.remove_prefix(end + 1);
  }
  return rest;
}

}  // namespace

bool MappedNames::Differ(const Names& names) {
  if (names.shown.empty() || names.nt_path.empty() ||
      native::EqualsIgnoringCase(names.shown, names.mapped) ||
      native::EqualsIgnoringCase(names.shown, names.nt_path)) {
    return false;
  }
  if (const auto known = known_.find(names); known != known_.end()) {
    return known->second;
  }
  return known_.emplace(names, Compare(names)).first->second;
}

bool MappedNames::Compare(const Names& names) const {
  if (on_share_(names.nt_path)) {
    const Result<std::wstring> shown = to_nt_(names.shown);
    const std::optional<std::wstring_view> one = shown ? RemotePart(*shown) : std::nullopt;
    const std::optional<std::wstring_view> other = RemotePart(names.nt_path);
    return !one || !other || !native::EqualsIgnoringCase(*one, *other);
  }
  const std::wstring shown = CheckedPath({.path = names.shown});
  if (!native::OnLocalDrive(shown)) {
    return true;
  }
  const Result<paths::FileIdentity> one = identify_(shown);
  const Result<paths::FileIdentity> other = identify_(CheckedPath({.nt_path = names.nt_path}));
  return !one || !other || !one->SameFile(*other);
}

}  // namespace qi::services::detail
