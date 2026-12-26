#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"
#include "qi/native/replacing_file.h"

namespace qi::native {

inline constexpr int kReplaceTries = 10;
inline constexpr std::chrono::milliseconds kRetryPause{25};
// How long MoveOrKeep tries, from its first move on, while the finished file is in use.
inline constexpr std::chrono::seconds kHeldBound{5};

// Sleeps for kRetryPause.
void PauseBetweenTries() noexcept;

// The time and the pause between two tries; a test gives its own.
struct RetryClock {
  std::function<std::chrono::steady_clock::time_point()> now = [] {
    return std::chrono::steady_clock::now();
  };
  std::function<void()> pause = &PauseBetweenTries;
};

// Calls `attempt`, which returns ERROR_SUCCESS or its Win32 error, until the result is neither
// ERROR_SHARING_VIOLATION nor ERROR_ACCESS_DENIED (another program has the file open), at
// most kReplaceTries times, kRetryPause apart. Returns the last result, or ERROR_CANCELLED once
// `stop` is requested, which it looks at before each try. Blocks.
[[nodiscard]] std::uint32_t TryWhileInUse(const std::stop_token& stop,
                                          const std::function<std::uint32_t()>& attempt,
                                          const RetryClock& clock = {});

// A finished file at its temporary name.
struct FinishedFile {
  std::wstring temporary{};
  // One rename of it to `to`, over a file there only with `replace`. Returns ERROR_SUCCESS or the
  // error MoveFileExW has for it.
  std::function<std::uint32_t(const std::wstring& to, bool replace)> move{};
};

// ReplacingFile::CommitOrKeep's moves of `file` to `path`.
[[nodiscard]] Result<PlacedFile> MoveOrKeep(const FinishedFile& file, const std::wstring& path,
                                            const std::stop_token& stop,
                                            const RetryClock& clock = {});

}  // namespace qi::native
