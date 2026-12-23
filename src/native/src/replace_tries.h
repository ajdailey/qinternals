#pragma once

#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"

namespace qi::native {

inline constexpr int kReplaceTries = 10;

// Calls `attempt`, which returns ERROR_SUCCESS or its Win32 error, until the result is neither
// ERROR_SHARING_VIOLATION nor ERROR_ACCESS_DENIED (another program has the file open), at
// most kReplaceTries times, 25 ms apart. Returns the last result, or ERROR_CANCELLED once `stop` is
// requested, which it looks at before each try. Blocks.
[[nodiscard]] std::uint32_t TryWhileInUse(const std::stop_token& stop,
                                          const std::function<std::uint32_t()>& attempt);

// One MoveFileExW of a finished file to `to`, over a file there only with `replace`. Returns
// ERROR_SUCCESS or its error.
using MoveCall = std::function<std::uint32_t(const std::wstring& to, bool replace)>;

// ReplacingFile::CommitOrKeep's moves of the finished file `from`, each through TryWhileInUse.
[[nodiscard]] Result<std::wstring> MoveOrKeep(const std::wstring& from, const std::wstring& path,
                                              const std::stop_token& stop, const MoveCall& move);

}  // namespace qi::native
