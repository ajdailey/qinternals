// File identity across hard links, a replace and a folder, with the handle count back at its start.

#include "qi/paths/file_identity.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string>

#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::paths {
namespace {

using test_support::HandleCountGuard;
using test_support::ScopedTempDir;
using test_support::ValueOf;

constexpr std::optional<std::int64_t> kUnchanged = 0;

void WriteText(const std::wstring& path, const char* text) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << text;
}

TEST(FileIdentityTest, TwoNamesOfOneFileHaveOneIdentity) {
  const ScopedTempDir dir;
  const std::wstring first = (dir.path() / L"first.txt").wstring();
  const std::wstring second = (dir.path() / L"second.txt").wstring();
  WriteText(first, "mock content");
  ASSERT_NE(CreateHardLinkW(second.c_str(), first.c_str(), nullptr), FALSE) << GetLastError();
  ASSERT_TRUE(Identify(first));  // Handles a first call caches stay out of the count.
  const HandleCountGuard guard;

  const Result<FileIdentity> a = Identify(first);
  const Result<FileIdentity> b = Identify(second);
  ASSERT_TRUE(a && b);
  EXPECT_TRUE(a->SameFile(*b));
  EXPECT_EQ(*a, *b);
  EXPECT_EQ(a->size, 12U);
  EXPECT_NE(a->last_write, 0U);
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(FileIdentityTest, AReplacedFileHasANewIdentity) {
  const ScopedTempDir dir;
  const std::wstring path = (dir.path() / L"target.txt").wstring();
  const std::wstring replacement = (dir.path() / L"replacement.txt").wstring();
  WriteText(path, "mock content");
  const Result<FileIdentity> before = Identify(path);
  WriteText(replacement, "mock content");
  ASSERT_NE(MoveFileExW(replacement.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING), FALSE)
      << GetLastError();
  const Result<FileIdentity> after = Identify(path);
  ASSERT_TRUE(before && after);
  EXPECT_FALSE(before->SameFile(*after));
  EXPECT_NE(*before, *after);
}

TEST(FileIdentityTest, AFolderHasAnIdentity) {
  const ScopedTempDir dir;
  const Result<FileIdentity> folder = Identify(dir.path().wstring());
  ASSERT_TRUE(folder);
  EXPECT_NE(folder->file_id, (std::array<std::uint8_t, 16>{}));
}

TEST(FileIdentityTest, AMissingFileFailsWithItsError) {
  const ScopedTempDir dir;
  const Result<FileIdentity> missing = Identify((dir.path() / L"missing.txt").wstring());
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code(), static_cast<std::uint32_t>(ERROR_FILE_NOT_FOUND));
}

}  // namespace
}  // namespace qi::paths
