#include "qi/test_support/scoped_temp_dir.h"

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <optional>

namespace qi::test_support {
namespace {

TEST(ScopedTempDirTest, CreatesAnEmptyDirectoryAndRemovesItsTree) {
  std::filesystem::path removed;
  {
    const ScopedTempDir dir;
    removed = dir.path();
    ASSERT_TRUE(std::filesystem::is_directory(dir.path()));
    EXPECT_TRUE(std::filesystem::is_empty(dir.path()));
    std::filesystem::create_directory(dir.path() / L"sub");
    std::ofstream(dir.path() / L"sub" / L"file.txt") << "mock";
  }
  EXPECT_FALSE(std::filesystem::exists(removed));
}

TEST(ScopedTempDirTest, TwoDirectoriesDiffer) {
  const ScopedTempDir first;
  const ScopedTempDir second;
  EXPECT_NE(first.path(), second.path());
}

// The path a directory left behind by the next test, for its cleanup. EXPECT_NONFATAL_FAILURE
// statements cannot use the test's local variables.
std::filesystem::path& LeftBehind() {
  static std::filesystem::path path;
  return path;
}

TEST(ScopedTempDirTest, AnOpenFileInsideFailsTheTest) {
  EXPECT_NONFATAL_FAILURE(
      {
        std::optional<wil::unique_hfile> file;
        const ScopedTempDir dir;
        LeftBehind() = dir.path();
        // No FILE_SHARE_DELETE: removing the file fails while this handle is open.
        file.emplace(CreateFileW((dir.path() / L"held.txt").c_str(), GENERIC_WRITE, 0, nullptr,
                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        ASSERT_TRUE(*file);
      },
      "cannot remove");
  std::filesystem::remove_all(LeftBehind());
  EXPECT_FALSE(std::filesystem::exists(LeftBehind()));
}

}  // namespace
}  // namespace qi::test_support
