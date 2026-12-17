#pragma once

#include <cstdint>
#include <optional>

#include "qi/common/expected.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich::detail {

// The headers of the file of `size` bytes that `read` reads, from its first 64 KiB; nullopt for a
// file that is no PE image. Fails with the error of `read`.
[[nodiscard]] Result<std::optional<pe::ImageHeaders>> ReadImageHeaders(std::uint64_t size,
                                                                       const pe::ReadRange& read);

}  // namespace qi::enrich::detail
