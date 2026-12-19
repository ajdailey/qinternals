#include "image_regions.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/text.h"
#include "qi/paths/share.h"

namespace qi::enrich::detail {

std::vector<std::uint64_t> MappingsOf(std::span<const ImageRegion> regions,
                                      const std::wstring& name, const paths::FileIdentity& file,
                                      const Identify& identify) {
  std::vector<std::uint64_t> bases;
  for (const ImageRegion& region : regions) {
    const std::wstring_view mapped = region.nt_name;
    // Only a region of the file's name is opened for its identity, and none on a share.
    if (!native::EqualsIgnoringCase(mapped.substr(mapped.find_last_of(L'\\') + 1), name) ||
        paths::OnShare(mapped)) {
      continue;
    }
    const Result<paths::FileIdentity> identity =
        identify(std::wstring(LR"(\\?\GLOBALROOT)").append(mapped));
    if (identity && identity->SameFile(file)) {
      bases.push_back(region.base);
    }
  }
  return bases;
}

}  // namespace qi::enrich::detail
