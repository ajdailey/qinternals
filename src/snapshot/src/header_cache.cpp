#include "header_cache.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "module_join.h"
#include "qi/native/files.h"
#include "qi/native/text.h"

namespace qi::snapshot::detail {
namespace {

constexpr std::array<std::wstring_view, 2> kRedirectors{L"\\Device\\Mup\\",
                                                        L"\\Device\\LanmanRedirector\\"};
constexpr std::wstring_view kDosDevices = L"\\??\\";

[[nodiscard]] bool StartsWith(std::wstring_view text, std::wstring_view prefix) {
  return native::EqualsIgnoringCase(text.substr(0, prefix.size()), prefix);
}

}  // namespace

bool OnShare(const ModuleRow& row) {
  const std::wstring_view nt_path = row.nt_path;
  if (!nt_path.starts_with(L'\\')) {  // HeaderPath then reads the loader path.
    return !native::OnLocalDrive(row.loader_path);
  }
  if (nt_path.starts_with(kDosDevices)) {  // A driver's path: \??\C:\... or \??\UNC\...
    return !native::OnLocalDrive(
        std::wstring(L"\\\\?\\").append(nt_path.substr(kDosDevices.size())));
  }
  return std::ranges::any_of(
      kRedirectors, [nt_path](std::wstring_view prefix) { return StartsWith(nt_path, prefix); });
}

bool HeaderCache::IgnoringCase::operator()(const std::wstring& left,
                                           const std::wstring& right) const {
  return native::CompareIgnoringCase(left, right) < 0;
}

std::optional<pe::ImageHeaders> HeaderCache::Get(const ModuleRow& row) {
  const std::wstring path = HeaderPath(row);
  if (path.empty() || (!shares_ && OnShare(row))) {
    return std::nullopt;
  }
  if (const auto found = headers_.find(path); found != headers_.end()) {
    return found->second;
  }
  Result<pe::ImageHeaders> read = reader_->Read(path);
  return headers_
      .emplace(path, read ? std::optional<pe::ImageHeaders>(*std::move(read)) : std::nullopt)
      .first->second;
}

}  // namespace qi::snapshot::detail
