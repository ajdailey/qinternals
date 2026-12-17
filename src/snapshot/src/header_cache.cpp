#include "header_cache.h"

#include <optional>
#include <string>
#include <utility>

#include "module_join.h"
#include "qi/native/text.h"
#include "qi/paths/share.h"

namespace qi::snapshot::detail {

bool OnShare(const ModuleRow& row) {
  // HeaderPath reads the loader path of a row without an NT path.
  return paths::OnShare(row.nt_path.starts_with(L'\\') ? row.nt_path : row.loader_path);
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
