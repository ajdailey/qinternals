#pragma once

#include <cstdint>

#include "qi/common/expected.h"

namespace qi::native {

// The process token's elevation type (TOKEN_ELEVATION_TYPE).
enum class ElevationType : std::uint8_t {
  kDefault,  // No split token: UAC off, the built-in Administrator, a service or a standard user.
  kFull,     // The elevated half of a split token.
  kLimited,  // The filtered half of a split token.
};

struct Elevation {
  bool elevated = false;  // TokenElevation: the token has the Administrators group enabled.
  ElevationType type = ElevationType::kDefault;
};

// The current process token's elevation, for the banner, About and the probe report.
[[nodiscard]] Result<Elevation> QueryElevation();

}  // namespace qi::native
