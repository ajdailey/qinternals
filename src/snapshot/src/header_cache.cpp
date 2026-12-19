#include "header_cache.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "module_join.h"
#include "qi/native/files.h"
#include "qi/native/text.h"
#include "qi/paths/share.h"

namespace qi::snapshot::detail {

bool HeaderCache::IgnoringCase::operator()(const std::wstring& left,
                                           const std::wstring& right) const {
  return native::CompareIgnoringCase(left, right) < 0;
}

std::optional<pe::ImageHeaders> HeaderCache::Get(const ModuleRow& row) {
  std::wstring path = HeaderPath(row);
  // HeaderPath gives the loader path of a row without an NT path, which the process writes.
  const bool stated = !row.nt_path.starts_with(L'\\');
  if (path.empty() || (stated && !native::OnLocalDrive(path)) ||
      (!shares_ && paths::OnShare(path))) {
    return std::nullopt;
  }
  constexpr std::wstring_view kLongPrefix = LR"(\\?\)";
  if (stated && !path.starts_with(kLongPrefix)) {
    // Read as named: without the prefix, a last name such as CON.dll or COM1.dll opens a device.
    path.insert(0, kLongPrefix);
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
