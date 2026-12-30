// HeldDirectory: the owner-only DACL, refusal of a junction, a file or a redirect in an earlier
// component, and the hold itself: the held folder and its parent refuse rename while the handle
// is open.

#include "qi/native/folders.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include "qi/native/devices.h"
#include "qi/native/known_folder.h"
#include "qi/native/system_info.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using test_support::HandleCountGuard;
using test_support::ScopedTempDir;

constexpr std::optional<std::int64_t> kUnchanged = 0;

// Creates the junction `link` -> `target` (mklink /J needs no elevation).
void MakeJunction(const fs::path& link, const fs::path& target) {
  const std::wstring command =
      std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul", link.wstring(), target.wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
}

// MoveFileExW without replacing; the Win32 error, 0 on success.
[[nodiscard]] DWORD Rename(const fs::path& from, const fs::path& to) {
  return MoveFileExW(from.c_str(), to.c_str(), 0) != 0 ? 0 : GetLastError();
}

// The first owner-only create and read-back of a process leaves 8 handles open (measured: first
// call only, none on repeats), assumed to be advapi32's first GetSecurityInfo, which loads
// ntmarta.dll and its state; held opens without security calls leave none. Runs one in `dir`
// before a handle guard.
void WarmUpOwnerOnly(const ScopedTempDir& dir) {
  const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(parent) << parent.error().ToString();
  const Result<HeldDirectory> warm = HeldDirectory::CreateOwnerOnly(*parent, L"warm");
  ASSERT_TRUE(warm) << warm.error().ToString();
  EXPECT_TRUE(HasOwnerOnlyAcl(warm->path()).value_or(false));
}

TEST(FoldersTest, OwnerOnlyFolderReadsBackOwnerOnly) {
  const ScopedTempDir dir;
  ASSERT_NO_FATAL_FAILURE(WarmUpOwnerOnly(dir));
  const HandleCountGuard guard;
  {
    const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
    ASSERT_TRUE(parent) << parent.error().ToString();
    const Result<HeldDirectory> logs = HeldDirectory::CreateOwnerOnly(*parent, L"logs");
    ASSERT_TRUE(logs) << logs.error().ToString();
    EXPECT_TRUE(fs::equivalent(logs->path(), dir.path() / L"logs"));
    EXPECT_TRUE(HasOwnerOnlyAcl(logs->path()).value_or(false));
    // A second call takes the existing folder.
    EXPECT_TRUE(HeldDirectory::CreateOwnerOnly(*parent, L"logs"));
    // The temp directory inherits its parent's entries: not owner-only.
    EXPECT_FALSE(HasOwnerOnlyAcl(dir.path().wstring()).value_or(true));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(FoldersTest, AFolderMadeForTheUserBelongsToTheUser) {
  const ScopedTempDir dir;
  const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(parent) << parent.error().ToString();
  const Result<HeldDirectory> made = HeldDirectory::CreateOwnerOnly(*parent, L"mine");
  ASSERT_TRUE(made) << made.error().ToString();
  const Result<bool> belongs = made->BelongsToUser();
  ASSERT_TRUE(belongs) << belongs.error().ToString();
  EXPECT_TRUE(*belongs);
  // The computer's own folder is another account's, and admits a read of its owner.
  const Result<std::wstring> windows_path = WindowsDirectory();
  const Result<HeldDirectory> windows = HeldDirectory::Open(windows_path.value_or(std::wstring()));
  ASSERT_TRUE(windows) << windows.error().ToString();
  const Result<bool> other = windows->BelongsToUser();
  ASSERT_TRUE(other) << other.error().ToString();
  EXPECT_FALSE(*other);
}

// The profile list names it, whatever the program that started this one put in the environment.
TEST(FoldersTest, TheEnvironmentDoesNotChooseTheProfileFolder) {
  const Result<std::wstring> before = UserProfileFolder();
  ASSERT_TRUE(before) << before.error().ToString();
  EXPECT_TRUE(fs::is_directory(*before)) << *before;
  EXPECT_FALSE(before->ends_with(L'\0'));
  const ScopedTempDir other;
  const std::wstring previous = EnvironmentVariable(L"USERPROFILE").value_or(std::wstring());
  const auto restore = wil::scope_exit([&previous] {
    SetEnvironmentVariableW(L"USERPROFILE", previous.empty() ? nullptr : previous.c_str());
  });
  ASSERT_TRUE(SetEnvironmentVariableW(L"USERPROFILE", other.path().c_str()));
  EXPECT_EQ(UserProfileFolder(), before);
}

TEST(FoldersTest, OwnerOnlyRepairsAnExistingFolder) {
  const ScopedTempDir dir;
  ASSERT_NO_FATAL_FAILURE(WarmUpOwnerOnly(dir));
  const HandleCountGuard guard;
  {
    ASSERT_TRUE(fs::create_directory(dir.path() / L"logs"));
    ASSERT_FALSE(HasOwnerOnlyAcl((dir.path() / L"logs").wstring()).value_or(true));
    const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
    ASSERT_TRUE(parent) << parent.error().ToString();
    ASSERT_TRUE(HeldDirectory::CreateOwnerOnly(*parent, L"logs"));
    EXPECT_TRUE(HasOwnerOnlyAcl((dir.path() / L"logs").wstring()).value_or(false));
  }
  EXPECT_EQ(guard.Delta(), kUnchanged);
}

TEST(FoldersTest, AJunctionIsRefusedAndItsTargetUnchanged) {
  const ScopedTempDir dir;
  const fs::path target = dir.path() / L"target";
  fs::create_directory(target);
  MakeJunction(dir.path() / L"logs", target);
  {
    const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
    ASSERT_TRUE(parent);
    const Result<HeldDirectory> logs = HeldDirectory::CreateOwnerOnly(*parent, L"logs");
    ASSERT_FALSE(logs);
    EXPECT_EQ(logs.error().code(), static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
    EXPECT_FALSE(HeldDirectory::Open((dir.path() / L"logs").wstring()));
  }
  EXPECT_FALSE(HasOwnerOnlyAcl(target.wstring()).value_or(true));
  fs::remove(dir.path() / L"logs");  // The junction, not its target.
}

TEST(FoldersTest, AJunctionInAnEarlierComponentIsDetected) {
  const ScopedTempDir dir;
  const fs::path target = dir.path() / L"target";
  fs::create_directories(target / L"QInternals");
  MakeJunction(dir.path() / L"Local", target);
  // The last component is a plain folder; the handle reaches target\QInternals.
  const Result<HeldDirectory> held =
      HeldDirectory::Open((dir.path() / L"Local" / L"QInternals").wstring());
  ASSERT_FALSE(held);
  EXPECT_EQ(held.error().code(), static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  // kAccept takes the folder where the handle landed.
  const Result<HeldDirectory> accepted =
      HeldDirectory::Open((dir.path() / L"Local" / L"QInternals").wstring(), FinalPath::kAccept);
  ASSERT_TRUE(accepted);
  EXPECT_TRUE(fs::equivalent(accepted->path(), target / L"QInternals"));
  fs::remove(dir.path() / L"Local");
}

TEST(FoldersTest, FollowOpensThroughAJunctionToItsTarget) {
  const ScopedTempDir dir;
  const fs::path target = dir.path() / L"target";
  fs::create_directory(target);
  MakeJunction(dir.path() / L"exe", target);
  const Result<HeldDirectory> followed =
      HeldDirectory::Open((dir.path() / L"exe").wstring(), FinalPath::kFollow);
  ASSERT_TRUE(followed) << followed.error().ToString();
  EXPECT_TRUE(fs::equivalent(followed->path(), target));
  EXPECT_FALSE(HeldDirectory::Open((dir.path() / L"exe").wstring(), FinalPath::kAccept));
  fs::remove(dir.path() / L"exe");  // The junction, not its target.
}

// The rule a parent's path must end at a separator: Foo is not under FooBar or the other way.
TEST(FoldersTest, IsAtOrUnderComparesWholeComponents) {
  const ScopedTempDir dir;
  fs::create_directories(dir.path() / L"Foo" / L"child");
  fs::create_directory(dir.path() / L"FooBar");
  Result<HeldDirectory> foo_held = HeldDirectory::Open((dir.path() / L"Foo").wstring());
  Result<HeldDirectory> child_held =
      HeldDirectory::Open((dir.path() / L"Foo" / L"child").wstring());
  Result<HeldDirectory> foo_bar_held = HeldDirectory::Open((dir.path() / L"FooBar").wstring());
  Result<HeldDirectory> root_held = HeldDirectory::Open(dir.path().root_path().wstring());
  for (const Result<HeldDirectory>* held : {&foo_held, &child_held, &foo_bar_held, &root_held}) {
    ASSERT_TRUE(*held) << held->error().ToString();
  }
  const HeldDirectory& foo = *foo_held;
  const HeldDirectory& child = *child_held;
  const HeldDirectory& foo_bar = *foo_bar_held;
  const HeldDirectory& root = *root_held;
  EXPECT_EQ(foo.IsAtOrUnder(foo), std::optional(true));
  EXPECT_EQ(child.IsAtOrUnder(foo), std::optional(true));
  EXPECT_EQ(foo.IsAtOrUnder(child), std::optional(false));
  EXPECT_EQ(foo_bar.IsAtOrUnder(foo), std::optional(false));
  EXPECT_EQ(foo.IsAtOrUnder(foo_bar), std::optional(false));
  EXPECT_EQ(foo.IsAtOrUnder(root), std::optional(true));
  EXPECT_EQ(root.IsAtOrUnder(foo), std::optional(false));
}

// A \\?\ path and its plain form compare equal: both sides of the final-path check drop the
// prefix.
TEST(FoldersTest, APrefixedPathMatchesItsFinalPath) {
  const ScopedTempDir dir;
  const Result<HeldDirectory> prefixed = HeldDirectory::Open(L"\\\\?\\" + dir.path().wstring());
  ASSERT_TRUE(prefixed) << prefixed.error().ToString();
  const Result<HeldDirectory> plain = HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(plain);
  EXPECT_EQ(prefixed->path(), plain->path());
}

// Final paths in different forms (a volume GUID name and a DOS name) are not comparable, so a guard
// on the answer refuses; the same forms compare by whole components.
TEST(FoldersTest, PathIsAtOrUnderRefusesToCompareMixedForms) {
  constexpr std::wstring_view kVolume = L"\\\\?\\Volume{0f0e0d0c-0000-0000-0000-000000000001}\\";
  const std::wstring under_volume = std::wstring(kVolume) + L"QInternals";
  EXPECT_EQ(PathIsAtOrUnder(under_volume, L"C:\\QInternals"), std::nullopt);
  EXPECT_EQ(PathIsAtOrUnder(L"C:\\QInternals", kVolume), std::nullopt);
  EXPECT_EQ(PathIsAtOrUnder(under_volume, kVolume), std::optional(true));
  EXPECT_EQ(PathIsAtOrUnder(L"C:\\x\\FooBar", L"C:\\x\\Foo"), std::optional(false));
  EXPECT_EQ(PathIsAtOrUnder(L"C:\\x\\Foo\\bar", L"C:\\x\\foo"), std::optional(true));
  EXPECT_EQ(PathIsAtOrUnder(L"C:\\x", L"C:\\"), std::optional(true));
}

// The tag rule files and folders share: only a name-surrogate tag is a refused link.
TEST(FoldersTest, OnlyNameSurrogateTagsAreLinks) {
  constexpr std::uint32_t kReparse = FILE_ATTRIBUTE_REPARSE_POINT;
  constexpr std::uint32_t kCloud = 0x9000601AU;  // IO_REPARSE_TAG_CLOUD_6 (OneDrive)
  EXPECT_TRUE(IsLinkReparseTag(kReparse, IO_REPARSE_TAG_MOUNT_POINT));
  EXPECT_TRUE(IsLinkReparseTag(kReparse, IO_REPARSE_TAG_SYMLINK));
  EXPECT_FALSE(IsLinkReparseTag(kReparse, kCloud));
  EXPECT_FALSE(IsLinkReparseTag(kReparse, IO_REPARSE_TAG_DEDUP));
  EXPECT_FALSE(IsLinkReparseTag(0, IO_REPARSE_TAG_SYMLINK));
}

TEST(FoldersTest, AFileIsRefused) {
  const ScopedTempDir dir;
  std::ofstream(dir.path() / L"logs") << "x";
  const Result<HeldDirectory> parent = HeldDirectory::Open(dir.path().wstring());
  ASSERT_TRUE(parent);
  const Result<HeldDirectory> logs = HeldDirectory::CreateOwnerOnly(*parent, L"logs");
  ASSERT_FALSE(logs);
  EXPECT_EQ(logs.error().code(), static_cast<std::uint32_t>(ERROR_DIRECTORY));
}

// The swap the hold prevents: rename the folder (or its parent) away and plant a junction in its
// place. While held, both renames fail; once released, the same rename succeeds.
TEST(FoldersTest, AHeldFolderAndItsParentCannotBeRenamed) {
  const ScopedTempDir dir;
  const fs::path settings = dir.path() / L"QInternals";
  const fs::path logs = settings / L"logs";
  fs::create_directories(logs);
  {
    const Result<HeldDirectory> held = HeldDirectory::Open(logs.wstring());
    ASSERT_TRUE(held);
    const DWORD held_error = Rename(logs, settings / L"moved");
    const DWORD parent_error = Rename(settings, dir.path() / L"moved");
    EXPECT_NE(held_error, 0U);
    EXPECT_NE(parent_error, 0U);
    EXPECT_TRUE(fs::exists(logs));
    // Files in the held folder are still created, renamed and deleted by name.
    std::ofstream(logs / L"a.log") << "x";
    const DWORD child_error = Rename(logs / L"a.log", logs / L"a.log.1");
    EXPECT_EQ(child_error, 0U);
    RecordProperty("held_rename_error", static_cast<int>(held_error));
    RecordProperty("parent_rename_error", static_cast<int>(parent_error));
    RecordProperty("child_rename_error", static_cast<int>(child_error));
    EXPECT_TRUE(fs::remove(logs / L"a.log.1"));
  }
  EXPECT_EQ(Rename(logs, settings / L"moved"), 0U);
}

}  // namespace
}  // namespace qi::native
