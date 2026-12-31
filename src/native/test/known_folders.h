#pragma once

// A test's folder in the place of the system's, and one that a program shares with nobody.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <filesystem>
#include <optional>
#include <vector>

#include "image_origin.h"
#include "qi/test_support/result_value.h"

namespace qi::native {

// SystemFolders with `folder` as the only one.
[[nodiscard]] inline std::vector<SystemFolder> Known(const std::filesystem::path& folder) {
  std::optional<SystemFolder> found =
      test_support::ValueOf(SystemFolderAt(folder.wstring())).value_or(std::nullopt);
  EXPECT_TRUE(found.has_value()) << folder;
  std::vector<SystemFolder> folders;
  if (found) {
    folders.push_back(*std::move(found));
  }
  return folders;
}

// `folder` open for reading with share mode 0.
[[nodiscard]] inline wil::unique_hfile OpenAlone(const std::filesystem::path& folder) {
  return wil::unique_hfile(CreateFileW(folder.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_BACKUP_SEMANTICS, nullptr));
}

}  // namespace qi::native
