// PinnedFile: the hash it accepts and refuses, and what nobody can do to the file while it is held.

#include "pinned_file.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>

#include "qi/native/files.h"
#include "qi/native/folders.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

// SHA-256 of "abc" (FIPS 180-4 example).
constexpr std::string_view kContent = "abc";
constexpr std::wstring_view kHash =
    L"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

[[nodiscard]] std::wstring Write(const std::filesystem::path& path, std::string_view content) {
  std::ofstream(path, std::ios::binary) << content;
  return path.wstring();
}

TEST(PinnedFileTest, Sha256OfAKnownText) {
  const Result<std::wstring> hash = Sha256(std::as_bytes(std::span(kContent)));
  ASSERT_TRUE(hash) << hash.error().ToString();
  EXPECT_EQ(*hash, kHash);
}

TEST(PinnedFileTest, RefusesAnotherContent) {
  const test_support::ScopedTempDir folder;
  const std::wstring path = Write(folder.path() / L"mock.dll", "abd");
  const Result<PinnedFile> file = PinnedFile::Open(path, kHash);
  ASSERT_FALSE(file);
  EXPECT_EQ(file.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_IMAGE_HASH));
  EXPECT_TRUE(file.error().operation().contains(kHash)) << file.error().operation();
}

TEST(PinnedFileTest, HoldsTheFileUnchanged) {
  const test_support::ScopedTempDir folder;
  const std::wstring path = Write(folder.path() / L"mock.dll", kContent);
  static_cast<void>(Write(folder.path() / L"other.dll", "other"));
  const Result<HeldDirectory> held = HeldDirectory::Open(folder.path().wstring());
  ASSERT_TRUE(held) << held.error().ToString();
  {
    const Result<PinnedFile> file = PinnedFile::Open(path, kHash);
    ASSERT_TRUE(file) << file.error().ToString();
    EXPECT_FALSE(RenameReplacing(*held, {.from = L"other.dll", .to = L"mock.dll"}));
    EXPECT_FALSE(RenameReplacing(*held, {.from = L"mock.dll", .to = L"moved.dll"}));
    EXPECT_FALSE(RemoveFile(*held, L"mock.dll"));
    const wil::unique_hfile writer(CreateFileW(path.c_str(), GENERIC_WRITE,
                                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    EXPECT_FALSE(writer);
  }
  const Result<void> replaced = RenameReplacing(*held, {.from = L"other.dll", .to = L"mock.dll"});
  EXPECT_TRUE(replaced) << replaced.error().ToString();
}

// The target has the pinned content: the link itself is what is refused.
TEST(PinnedFileTest, RefusesALink) {
  const test_support::ScopedTempDir folder;
  const std::wstring target = Write(folder.path() / L"target.dll", kContent);
  const std::wstring link = (folder.path() / L"mock.dll").wstring();
  if (CreateSymbolicLinkW(link.c_str(), target.c_str(),
                          SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) == 0) {
    const DWORD error = GetLastError();
    ASSERT_EQ(error, static_cast<DWORD>(ERROR_PRIVILEGE_NOT_HELD));
    GTEST_SKIP() << "a symbolic link needs an elevated token or developer mode";
  }
  const Result<PinnedFile> file = PinnedFile::Open(link, kHash);
  ASSERT_FALSE(file);
  EXPECT_EQ(file.error().code(), static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  EXPECT_TRUE(file.error().operation().contains(L"target.dll")) << file.error().operation();
}

// A writer that is already there could change the file after the hash.
TEST(PinnedFileTest, RefusesAFileOpenForWriting) {
  const test_support::ScopedTempDir folder;
  const std::wstring path = Write(folder.path() / L"mock.dll", kContent);
  const wil::unique_hfile writer(CreateFileW(path.c_str(), GENERIC_WRITE,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(writer);
  const Result<PinnedFile> file = PinnedFile::Open(path, kHash);
  ASSERT_FALSE(file);
  EXPECT_EQ(file.error().code(), static_cast<std::uint32_t>(ERROR_SHARING_VIOLATION));
}

}  // namespace
}  // namespace qi::native
