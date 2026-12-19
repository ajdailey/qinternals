#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::detail {

// An image mapping of a process: its base and the NT path of its file (GetMappedFileNameW).
struct ImageRegion {
  std::uint64_t base = 0;
  std::wstring nt_name;
};

// Opens a path for the identity of its file (paths::Identify).
using Identify = std::function<Result<paths::FileIdentity>(const std::wstring& path)>;

// The bases among `regions` that map `file`, whose name is `name` ("a.exe"): a region of that name
// whose path paths::OnShare does not hold is opened through `identify` and kept for `file`'s
// identity. A region on a share, which a process can map from a server of its choice, is never
// opened.
[[nodiscard]] std::vector<std::uint64_t> MappingsOf(std::span<const ImageRegion> regions,
                                                    const std::wstring& name,
                                                    const paths::FileIdentity& file,
                                                    const Identify& identify);

}  // namespace qi::enrich::detail
