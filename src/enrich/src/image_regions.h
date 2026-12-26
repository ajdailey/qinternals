#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::detail {

// An image mapping of a process, with the NT path of its file (GetMappedFileNameW).
struct ImageRegion {
  std::uint64_t base = 0;
  std::uint64_t size = 0;  // Of the whole mapping.
  std::wstring nt_name;
};

// Opens a path for the identity of its file (paths::Identify).
using Identify = std::function<Result<paths::FileIdentity>(const std::wstring& path)>;

// How much of a process's mappings of one file is compared, and what a small mapping counts for at
// least: at most 1,024 mappings. A process maps its own image once, or a few times to read it.
inline constexpr std::uint64_t kMostMappedBytes = std::uint64_t{1} << 30;
inline constexpr std::uint64_t kLeastMappedBytes = std::uint64_t{1} << 20;

struct FileMappings {
  std::vector<std::uint64_t> bases{};
  // Set when `bases` is not every mapping of the file.
  std::optional<Error> left_out = std::nullopt;
};

// The bases of the mappings among `regions`, the first and those after it that fit in
// kMostMappedBytes with the ones before, that map `file`, whose name is `name`
// ("a.exe"): a region of that name whose path paths::OnShare does not hold is opened through
// `identify`, each path once, and kept for `file`'s identity. A region on a share, which a process
// can map from a server of its choice, is never opened. Nothing is opened once `stop` is requested.
[[nodiscard]] FileMappings MappingsOf(std::span<const ImageRegion> regions,
                                      const std::wstring& name, const paths::FileIdentity& file,
                                      const Identify& identify, const std::stop_token& stop);

}  // namespace qi::enrich::detail
