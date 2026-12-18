// Renames and deletes by path, as another program would, to test what a held handle refuses.

#pragma once

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <filesystem>
#include <thread>

namespace qi::enrich::testing {

inline constexpr std::chrono::milliseconds kRenamePoll{10};

// The error of renaming `path` to <path>.moved; 0 when it renamed, and then it is renamed back.
[[nodiscard]] inline DWORD RenameAndBack(const std::filesystem::path& path) {
  std::filesystem::path moved = path;
  moved += L".moved";
  if (MoveFileExW(path.c_str(), moved.c_str(), 0) == FALSE) {
    return GetLastError();
  }
  if (MoveFileExW(moved.c_str(), path.c_str(), 0) == FALSE) {
    const DWORD error = GetLastError();
    ADD_FAILURE() << "not renamed back: " << moved << ": " << error;
  }
  return 0;
}

// Whether `error` is what a rename or delete gets from an open file that shares no delete, or
// from a folder with an open file below it.
[[nodiscard]] inline bool IsRefused(DWORD error) {
  return error == static_cast<DWORD>(ERROR_SHARING_VIOLATION) ||
         error == static_cast<DWORD>(ERROR_ACCESS_DENIED);
}

// Whether `path` renames within `bound`. A handle another thread holds can close just after the
// answer the test waited for.
[[nodiscard]] inline bool RenamesWithin(const std::filesystem::path& path,
                                        std::chrono::milliseconds bound) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  for (;;) {
    const DWORD error = RenameAndBack(path);
    if (error == 0) {
      return true;
    }
    if (!IsRefused(error) || std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(kRenamePoll);
  }
}

}  // namespace qi::enrich::testing
