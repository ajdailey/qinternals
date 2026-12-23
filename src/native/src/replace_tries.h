#pragma once

#include <cstdint>
#include <functional>
#include <stop_token>

namespace qi::native {

inline constexpr int kReplaceTries = 10;

// Calls `attempt`, which returns ERROR_SUCCESS or its Win32 error, until the result is neither
// ERROR_SHARING_VIOLATION nor ERROR_ACCESS_DENIED (another program has the file open), at
// most kReplaceTries times, 25 ms apart. Returns the last result, or ERROR_CANCELLED once `stop` is
// requested, which it looks at before each try. Blocks.
[[nodiscard]] std::uint32_t TryWhileInUse(const std::stop_token& stop,
                                          const std::function<std::uint32_t()>& attempt);

}  // namespace qi::native
