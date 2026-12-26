#pragma once

#include <array>
#include <cstddef>
#include <span>

#include "qi/common/expected.h"

namespace qi::native {

inline constexpr std::size_t kSha256Bytes = 32;
using Sha256Digest = std::array<std::byte, kSha256Bytes>;

// The SHA-256 of `bytes` (BCryptHash). ERROR_FILE_TOO_LARGE for 4 GiB or more.
[[nodiscard]] Result<Sha256Digest> DigestOf(std::span<const std::byte> bytes);

}  // namespace qi::native
