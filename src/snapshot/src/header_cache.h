#pragma once

#include <map>
#include <optional>
#include <string>

#include "qi/pe/pe_image.h"
#include "qi/snapshot/module_snapshot.h"
#include "qi/snapshot/module_snapshotter.h"

namespace qi::snapshot::detail {

// Whether the file of an image row is on a share or a mapped drive: an NT path under the network
// redirectors (\Device\Mup, \Device\LanmanRedirector), or a Win32 path native::OnLocalDrive
// refuses.
[[nodiscard]] bool OnShare(const ModuleRow& row);

// The headers of each image file a snapshot reads, once per file, keyed by path without case.
class HeaderCache {
 public:
  // `reader` outlives the cache. Without `shares`, a file on a share is not read.
  HeaderCache(HeaderReader& reader, bool shares) : reader_(&reader), shares_(shares) {}

  // The headers of `row`'s file; nullopt for a row without one, or one not read.
  [[nodiscard]] std::optional<pe::ImageHeaders> Get(const ModuleRow& row);

 private:
  struct IgnoringCase {
    [[nodiscard]] bool operator()(const std::wstring& left, const std::wstring& right) const;
  };

  HeaderReader* reader_;
  bool shares_;
  std::map<std::wstring, std::optional<pe::ImageHeaders>, IgnoringCase> headers_;
};

}  // namespace qi::snapshot::detail
