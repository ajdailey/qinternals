#include "image_regions.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/text.h"
#include "qi/paths/share.h"

namespace qi::enrich::detail {

FileMappings MappingsOf(std::span<const ImageRegion> regions, const std::wstring& name,
                        const paths::FileIdentity& file, const Identify& identify,
                        const std::stop_token& stop) {
  constexpr std::uint32_t kErrorCancelled = 1223;       // ERROR_CANCELLED
  constexpr std::uint32_t kErrorNotEnoughQuota = 1816;  // ERROR_NOT_ENOUGH_QUOTA
  FileMappings mappings;
  std::uint64_t bytes = 0;
  std::map<std::wstring_view, bool> of_file;  // By path.
  for (const ImageRegion& region : regions) {
    const std::wstring_view mapped = region.nt_name;
    // Only a region of the file's name is opened for its identity, and none on a share.
    if (!native::EqualsIgnoringCase(mapped.substr(mapped.find_last_of(L'\\') + 1), name) ||
        paths::OnShare(mapped)) {
      continue;
    }
    auto known = of_file.find(mapped);
    if (known == of_file.end()) {
      if (stop.stop_requested()) {
        mappings.left_out = Error::Win32(kErrorCancelled, L"image comparison canceled");
        return mappings;
      }
      const Result<paths::FileIdentity> identity =
          identify(std::wstring(LR"(\\?\GLOBALROOT)").append(mapped));
      known = of_file.emplace(mapped, identity && identity->SameFile(file)).first;
    }
    if (!known->second) {
      continue;
    }
    bytes += std::max(region.size, kLeastMappedBytes);
    if (!mappings.bases.empty() && bytes > kMostMappedBytes) {
      mappings.left_out =
          Error::Win32(kErrorNotEnoughQuota, L"image: not every mapping of the file was compared");
      return mappings;
    }
    mappings.bases.push_back(region.base);
  }
  return mappings;
}

}  // namespace qi::enrich::detail
