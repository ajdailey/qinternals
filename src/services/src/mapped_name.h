#pragma once

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/expected.h"
#include "qi/paths/file_identity.h"

namespace qi::services::detail {

// Whether the path a module row shows names the file that is mapped. A process writes its loader
// list, so the two can be different files. One search's thread uses it, and each pair of paths is
// compared once.
//
// - Paths that differ in more than case can still name one file (a short name, a folder link, a
//   hard link), so both files' identities decide, each opened for its attributes alone. A path that
//   names no file, or whose file cannot be opened, is another one.
// - The shown path is opened only where native::OnLocalDrive accepts it: else it is another file.
// - A mapped file on a share is not opened. The shown path, in NT form, must name the same server,
//   share and path, or it is another file: also for another name of the same server.
class MappedNames {
 public:
  using Identify = std::function<Result<paths::FileIdentity>(const std::wstring& path)>;
  // paths::PathMap::ToNt.
  using ToNt = std::function<Result<std::wstring>(const std::wstring& path)>;
  // paths::OnShare.
  using OnShare = std::function<bool(std::wstring_view path)>;
  MappedNames(Identify identify, ToNt to_nt, OnShare on_share)
      : identify_(std::move(identify)), to_nt_(std::move(to_nt)), on_share_(std::move(on_share)) {}

  struct Names {
    std::wstring shown;    // The path the row shows, in display form (paths::PathMap::ToDisplay).
    std::wstring nt_path;  // Of the mapped file.
    std::wstring mapped;   // `nt_path` through the path map.

    friend auto operator<=>(const Names&, const Names&) = default;
  };
  [[nodiscard]] bool Differ(const Names& names);

 private:
  [[nodiscard]] bool Compare(const Names& names) const;

  Identify identify_;
  ToNt to_nt_;
  OnShare on_share_;
  std::map<Names, bool> known_;
};

}  // namespace qi::services::detail
