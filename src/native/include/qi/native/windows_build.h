#pragma once

#include <cstdint>

#include "qi/common/expected.h"

namespace qi::native {

struct WindowsBuild {
  std::uint32_t major = 0;
  std::uint32_t minor = 0;
  std::uint32_t build = 0;
};

// The running Windows version from RtlGetVersion, which reports the real version whatever the
// executable's manifest declares (GetVersionExW does not). Fails with ERROR_PROC_NOT_FOUND when
// ntdll does not export it.
[[nodiscard]] Result<WindowsBuild> QueryWindowsBuild();

}  // namespace qi::native
