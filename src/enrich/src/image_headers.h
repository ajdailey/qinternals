#pragma once

#include <cstdint>
#include <optional>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/pe/pe_image.h"

namespace qi::enrich::detail {

// The headers of the file of `size` bytes that `read` reads, from its first 64 KiB; nullopt for a
// file that is no PE image. Fails with the error of `read`.
[[nodiscard]] Result<std::optional<pe::ImageHeaders>> ReadImageHeaders(std::uint64_t size,
                                                                       const pe::ReadRange& read);

// The sign of a packer in `headers` (pe::FindPackedSign), as the model names it.
[[nodiscard]] std::optional<PackedSign> PackedSignOf(const pe::ImageHeaders& headers);

}  // namespace qi::enrich::detail
