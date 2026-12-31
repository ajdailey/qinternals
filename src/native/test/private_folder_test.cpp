// PrivateFolder: a missing folder made owner-only, children and files created, moved and deleted by
// handle; an existing folder another account can write refused; a junction below it and a file with
// a second hard link refused.

#include "qi/native/private_folder.h"

#include <gtest/gtest.h>
#include <windows.h>
// aclapi.h and sddl.h need windows.h first.
#include <aclapi.h>
#include <sddl.h>
#include <wil/resource.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "folder_security.h"
#include "qi/common/expected.h"
#include "qi/native/folders.h"
#include "qi/native/processes.h"
#include "qi/test_support/fake_run_user.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using test_support::FakeRunUser;
using Create = PrivateFolder::Create;
using Ancestors = PrivateFolder::Ancestors;

constexpr std::array<std::byte, 4> kBytes{std::byte{'m'}, std::byte{'o'}, std::byte{'c'},
                                          std::byte{'k'}};

[[nodiscard]] std::uint32_t CodeOf(const auto& result) {
  return result ? 0U : result.error().code();
}

// Creates the junction `link` -> `target` (mklink /J needs no elevation).
void MakeJunction(const fs::path& link, const fs::path& target) {
  const std::wstring command =
      std::format(L"cmd.exe /d /c mklink /J \"{}\" \"{}\" >nul", link.wstring(), target.wstring());
  ASSERT_EQ(_wsystem(command.c_str()), 0);
}

// Adds an entry giving Everyone `rights` on `folder`.
void GrantEveryone(const fs::path& folder, DWORD rights) {
  std::array<BYTE, SECURITY_MAX_SID_SIZE> sid{};
  DWORD size = sizeof(sid);
  ASSERT_NE(CreateWellKnownSid(WinWorldSid, nullptr, sid.data(), &size), FALSE);
  PACL old_dacl = nullptr;
  wil::unique_hlocal descriptor;
  ASSERT_EQ(GetNamedSecurityInfoW(folder.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                  nullptr, nullptr, &old_dacl, nullptr, descriptor.put()),
            static_cast<DWORD>(ERROR_SUCCESS));
  EXPLICIT_ACCESS_W access{};
  access.grfAccessPermissions = rights;
  access.grfAccessMode = GRANT_ACCESS;
  access.grfInheritance = NO_INHERITANCE;
  BuildTrusteeWithSidW(&access.Trustee, sid.data());
  PACL new_dacl = nullptr;
  ASSERT_EQ(SetEntriesInAclW(1, &access, old_dacl, &new_dacl), static_cast<DWORD>(ERROR_SUCCESS));
  const wil::unique_hlocal owned(new_dacl);
  std::wstring path = folder.wstring();
  ASSERT_EQ(SetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                  nullptr, new_dacl, nullptr),
            static_cast<DWORD>(ERROR_SUCCESS));
}

TEST(PrivateFolderTest, MakesAndUsesEverythingByHandle) {
  const test_support::ScopedTempDir dir;
  const fs::path root = dir.path() / L"Symbols";
  EXPECT_EQ(CodeOf(PrivateFolder::Open(root.wstring(), Create::kNo, Ancestors::kTrusted)),
            static_cast<std::uint32_t>(ERROR_FILE_NOT_FOUND));
  const Result<PrivateFolder> cache =
      PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kTrusted);
  ASSERT_TRUE(cache) << cache.error().ToString();
  EXPECT_EQ(HasOwnerOnlyAcl(root.wstring()), Result<bool>(true));
  EXPECT_EQ(CodeOf(cache->Child(L"mock.pdb", Create::kNo)),
            static_cast<std::uint32_t>(ERROR_FILE_NOT_FOUND));
  const Result<PrivateFolder> key =
      cache->Child(L"mock.pdb", Create::kIfMissing).and_then([](const PrivateFolder& name) {
        return name.Child(L"ABC1", Create::kIfMissing);
      });
  ASSERT_TRUE(key) << key.error().ToString();
  EXPECT_EQ(fs::path(key->path()), root / L"mock.pdb" / L"ABC1");
  EXPECT_EQ(HasOwnerOnlyAcl(key->path()), Result<bool>(true));
  {
    const Result<PrivateFile> file = cache->NewFile(L"qi-download-1-0.partial");
    ASSERT_TRUE(file) << file.error().ToString();
    EXPECT_EQ(CodeOf(cache->NewFile(L"qi-download-1-0.partial")),
              static_cast<std::uint32_t>(ERROR_FILE_EXISTS));
    ASSERT_TRUE(file->Write(kBytes));
    EXPECT_EQ(file->Size(), Result<std::uint64_t>(kBytes.size()));
    EXPECT_EQ(file->Read({.offset = 1, .count = 2}),
              Result<std::vector<std::byte>>(std::vector<std::byte>{kBytes.at(1), kBytes.at(2)}));
    const Result<void> moved = file->MoveInto(*key, L"mock.pdb");
    ASSERT_TRUE(moved) << moved.error().ToString();
  }
  EXPECT_FALSE(fs::exists(root / L"qi-download-1-0.partial"));
  {
    const Result<PrivateFile> kept = key->ExistingFile(L"mock.pdb");
    ASSERT_TRUE(kept) << kept.error().ToString();
    EXPECT_EQ(kept->Size(), Result<std::uint64_t>(kBytes.size()));
  }
  ASSERT_TRUE(key->RemoveFile(L"mock.pdb"));
  EXPECT_FALSE(fs::exists(root / L"mock.pdb" / L"ABC1" / L"mock.pdb"));
  {
    const Result<PrivateFile> doomed = cache->NewFile(L"qi-download-1-1.partial");
    ASSERT_TRUE(doomed);
    ASSERT_TRUE(doomed->Delete());
  }
  EXPECT_FALSE(fs::exists(root / L"qi-download-1-1.partial"));
}

TEST(PrivateFolderTest, AFolderAnotherAccountCanWriteIsRefused) {
  const test_support::ScopedTempDir dir;
  const fs::path root = dir.path() / L"Store";
  fs::create_directory(root);
  ASSERT_NO_FATAL_FAILURE(GrantEveryone(root, FILE_GENERIC_WRITE));
  const Result<PrivateFolder> refused =
      PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kTrusted);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), static_cast<std::uint32_t>(ERROR_ACCESS_DENIED));
  EXPECT_TRUE(refused.error().operation().contains(L"S-1-1-0")) << refused.error().ToString();

  // The same for a folder below a private one.
  const Result<PrivateFolder> cache = PrivateFolder::Open((dir.path() / L"Symbols").wstring(),
                                                          Create::kIfMissing, Ancestors::kTrusted);
  ASSERT_TRUE(cache) << cache.error().ToString();
  fs::create_directory(dir.path() / L"Symbols" / L"open.pdb");
  ASSERT_NO_FATAL_FAILURE(GrantEveryone(dir.path() / L"Symbols" / L"open.pdb", FILE_GENERIC_WRITE));
  EXPECT_EQ(CodeOf(cache->Child(L"open.pdb", Create::kNo)),
            static_cast<std::uint32_t>(ERROR_ACCESS_DENIED));
}

// A folder above a chosen cache that another account can delete or rename is refused with kChecked;
// kTrusted, the default cache's mode, does not look above.
TEST(PrivateFolderTest, AnAncestorAnotherAccountCanRenameIsRefused) {
  const test_support::ScopedTempDir dir;
  const fs::path team = dir.path() / L"Team";
  fs::create_directory(team);
  ASSERT_NO_FATAL_FAILURE(GrantEveryone(team, DELETE));
  const fs::path root = team / L"Symbols";
  const Result<PrivateFolder> refused =
      PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kChecked);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), static_cast<std::uint32_t>(ERROR_ACCESS_DENIED));
  EXPECT_TRUE(refused.error().operation().contains(L"S-1-1-0")) << refused.error().ToString();
  EXPECT_TRUE(PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kTrusted));
}

// The first start of an installed QInternals: %LOCALAPPDATA% has no folder of it. The parent takes
// the security of the folder above, the private folder is owner-only.
TEST(PrivateFolderTest, AMissingParentIsMadeToo) {
  const test_support::ScopedTempDir dir;
  const fs::path parent = dir.path() / L"QInternals";
  const fs::path root = parent / L"Symbols";
  const Result<PrivateFolder> made =
      PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kTrusted);
  ASSERT_TRUE(made) << made.error().ToString();
  EXPECT_EQ(HasOwnerOnlyAcl(root.wstring()), Result<bool>(true));
  EXPECT_EQ(HasOwnerOnlyAcl(parent.wstring()), Result<bool>(false));
}

// Two missing levels are not made, and nothing is made through a junction above.
TEST(PrivateFolderTest, AMissingParentIsMadeInItsOwnParentAlone) {
  const test_support::ScopedTempDir dir;
  const fs::path elsewhere = dir.path() / L"elsewhere";
  const fs::path local = dir.path() / L"Local";
  ASSERT_TRUE(fs::create_directory(elsewhere));
  for (const Ancestors ancestors : {Ancestors::kTrusted, Ancestors::kChecked}) {
    EXPECT_FALSE(PrivateFolder::Open((local / L"QInternals" / L"Symbols").wstring(),
                                     Create::kIfMissing, ancestors));
    EXPECT_FALSE(fs::exists(local));
  }
  ASSERT_NO_FATAL_FAILURE(MakeJunction(local, elsewhere));
  EXPECT_EQ(CodeOf(PrivateFolder::Open((local / L"QInternals" / L"Symbols").wstring(),
                                       Create::kIfMissing, Ancestors::kTrusted)),
            static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  EXPECT_TRUE(fs::is_empty(elsewhere));
  fs::remove(local);  // The junction, not its target.
}

// A refused folder above leaves nothing made: the check runs before the missing folders are made.
TEST(PrivateFolderTest, ARefusedAncestorLeavesNothingMade) {
  const test_support::ScopedTempDir dir;
  const fs::path bad = dir.path() / L"Bad";
  fs::create_directory(bad);
  ASSERT_NO_FATAL_FAILURE(GrantEveryone(bad, DELETE));
  const fs::path root = bad / L"Team" / L"Symbols";
  EXPECT_FALSE(PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kChecked));
  EXPECT_FALSE(fs::exists(bad / L"Team"));
}

// With administrator rights, or when they cannot be read, one or two missing folders of a chosen
// path are made only in a folder of the user.
TEST(PrivateFolderTest, AnElevatedRunMakesNothingBelowAFolderThatIsNotTheUsers) {
  FakeRunUser user;
  for (const Result<bool>& elevated :
       {Result<bool>(true), Result<bool>(std::unexpected(Error::Win32(1, L"mock elevation")))}) {
    user.elevated = elevated;
    const test_support::ScopedTempDir dir;
    for (const fs::path& root : {dir.path() / L"Symbols", dir.path() / L"Team" / L"Symbols"}) {
      const Result<PrivateFolder> refused =
          PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kChecked, user);
      EXPECT_EQ(CodeOf(refused), PrivateFolder::kCannotMake);
      EXPECT_TRUE(fs::equivalent(user.owner_of, dir.path())) << "asked of the folder that exists";
      EXPECT_TRUE(fs::is_empty(dir.path()));
    }
    // A folder that exists is used (inherited_security_test.cpp).
    const fs::path made = dir.path() / L"Made";
    ASSERT_TRUE(PrivateFolder::Open(made.wstring(), Create::kIfMissing, Ancestors::kTrusted));
    EXPECT_TRUE(PrivateFolder::Open(made.wstring(), Create::kIfMissing, Ancestors::kChecked, user));
  }
}

TEST(PrivateFolderTest, MissingFoldersAreMadeBelowAFolderOfTheUserOrUnelevated) {
  const test_support::ScopedTempDir dir;
  FakeRunUser in_profile;
  in_profile.elevated = true;
  in_profile.profile = dir.path().wstring();
  FakeRunUser owner;
  owner.elevated = true;
  owner.owns = true;
  FakeRunUser unelevated;
  int number = 0;
  for (const FakeRunUser* user : {&in_profile, &owner, &unelevated}) {
    const fs::path one = dir.path() / std::format(L"One {}", ++number);
    const fs::path two = dir.path() / std::format(L"Two {}", number) / L"Symbols";
    for (const fs::path& root : {one, two}) {
      const Result<PrivateFolder> made =
          PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kChecked, *user);
      ASSERT_TRUE(made) << made.error().ToString();
      EXPECT_EQ(HasOwnerOnlyAcl(root.wstring()), Result<bool>(true));
    }
  }
  EXPECT_EQ(unelevated.asked, 0);
}

// DELETE on a volume root grants nothing, so the root's check leaves it out; any other folder's
// check counts it.
TEST(PrivateFolderTest, DeleteCountsAboveAFolderButNotOnARoot) {
  const test_support::ScopedTempDir dir;
  const fs::path folder = dir.path() / L"Above";
  fs::create_directory(folder);
  ASSERT_NO_FATAL_FAILURE(GrantEveryone(folder, DELETE));
  DWORD size = 0;
  static_cast<void>(GetTokenInformation(GetCurrentProcessToken(), TokenUser, nullptr, 0, &size));
  std::vector<std::byte> user(size);
  ASSERT_NE(GetTokenInformation(GetCurrentProcessToken(), TokenUser, user.data(), size, &size),
            FALSE);
  TOKEN_USER token{};
  std::memcpy(&token, user.data(), sizeof(token));
  std::wstring final_path;
  const Result<wil::unique_hfile> handle =
      detail::OpenHeldFolder(folder.wstring(), READ_CONTROL, final_path);
  ASSERT_TRUE(handle) << handle.error().ToString();
  EXPECT_FALSE(detail::CheckNoOtherRenamer(handle->get(), folder.wstring(), token.User.Sid, false));
  EXPECT_TRUE(detail::CheckNoOtherRenamer(handle->get(), folder.wstring(), token.User.Sid, true));
}

// The condition of an entry counts as true: one that grants no write is no reason to refuse.
TEST(PrivateFolderTest, AConditionalEntryCountsByItsRights) {
  struct Case {
    const wchar_t* entry;
    bool writer;
    bool heir;
    bool renamer;
  };
  constexpr std::array kCases{
      Case{.entry = L"(XA;OICI;0x1200A9;;;WD;(Member_of {SID(BU)}))",
           .writer = true,
           .heir = true,
           .renamer = true},
      Case{.entry = L"(XD;OICI;FA;;;WD;(Member_of {SID(BG)}))",
           .writer = true,
           .heir = true,
           .renamer = true},
      Case{.entry = L"(XA;;0x2;;;WD;(Member_of {SID(BU)}))",
           .writer = false,
           .heir = true,
           .renamer = true},
      Case{.entry = L"(XA;OICIIO;0x2;;;WD;(Member_of {SID(BU)}))",
           .writer = true,
           .heir = false,
           .renamer = true},
      Case{.entry = L"(XA;;SD;;;WD;(Member_of {SID(BU)}))",
           .writer = false,
           .heir = true,
           .renamer = false},
  };
  const auto user = detail::ProcessUser::Query();
  ASSERT_TRUE(user) << user.error().ToString();
  const auto account = ProcessHandle::Current().User();
  ASSERT_TRUE(account) << account.error().ToString();
  for (const Case& entry : kCases) {
    const test_support::ScopedTempDir dir;
    const std::wstring sddl = std::format(L"D:P(A;OICI;FA;;;{}){}", account->text, entry.entry);
    wil::unique_hlocal_security_descriptor security;
    ASSERT_NE(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                   security.put(), nullptr),
              FALSE)
        << sddl;
    const std::wstring path = dir.path().wstring();
    ASSERT_NE(SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, security.get()), FALSE);
    std::wstring final_path;
    const Result<wil::unique_hfile> folder = detail::OpenHeldFolder(path, READ_CONTROL, final_path);
    ASSERT_TRUE(folder) << folder.error().ToString();
    EXPECT_EQ(detail::CheckNoOtherWriter(folder->get(), path, user->sid()).has_value(),
              entry.writer)
        << entry.entry;
    EXPECT_EQ(detail::CheckNoOtherHeir(folder->get(), path, user->sid()).has_value(), entry.heir)
        << entry.entry;
    EXPECT_EQ(detail::CheckNoOtherRenamer(folder->get(), path, user->sid(), false).has_value(),
              entry.renamer)
        << entry.entry;
  }
}

// A PDB held for a lookup is not replaced: the rename fails, and the held file stays as it was.
TEST(PrivateFolderTest, AHeldFileIsNotReplaced) {
  const test_support::ScopedTempDir dir;
  const Result<PrivateFolder> cache = PrivateFolder::Open((dir.path() / L"Symbols").wstring(),
                                                          Create::kIfMissing, Ancestors::kTrusted);
  ASSERT_TRUE(cache) << cache.error().ToString();
  {
    const Result<PrivateFile> first = cache->NewFile(L"first.partial");
    ASSERT_TRUE(first && first->Write(kBytes));
    ASSERT_TRUE(first->MoveInto(*cache, L"mock.pdb"));
  }
  const Result<PrivateFile> held = cache->ExistingFile(L"mock.pdb");
  ASSERT_TRUE(held) << held.error().ToString();
  const Result<PrivateFile> second = cache->NewFile(L"second.partial");
  ASSERT_TRUE(second);
  const Result<void> replaced = second->MoveInto(*cache, L"mock.pdb");
  EXPECT_FALSE(replaced);
  EXPECT_EQ(held->Size(), Result<std::uint64_t>(kBytes.size()));
  EXPECT_FALSE(cache->RemoveFile(L"mock.pdb")) << "no delete while held";
}

TEST(PrivateFolderTest, AJunctionOrASecondHardLinkBelowIsRefused) {
  const test_support::ScopedTempDir dir;
  const fs::path root = dir.path() / L"Symbols";
  const Result<PrivateFolder> cache =
      PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kTrusted);
  ASSERT_TRUE(cache) << cache.error().ToString();
  const fs::path elsewhere = dir.path() / L"elsewhere";
  fs::create_directory(elsewhere);
  ASSERT_NO_FATAL_FAILURE(MakeJunction(root / L"mock.pdb", elsewhere));
  for (const Create create : {Create::kNo, Create::kIfMissing}) {
    EXPECT_EQ(CodeOf(cache->Child(L"mock.pdb", create)),
              static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  }
  std::ofstream(root / L"plain.pdb") << "mock";
  ASSERT_NE(
      CreateHardLinkW((elsewhere / L"second").c_str(), (root / L"plain.pdb").c_str(), nullptr),
      FALSE);
  EXPECT_EQ(CodeOf(cache->ExistingFile(L"plain.pdb")),
            static_cast<std::uint32_t>(ERROR_REPARSE_POINT_ENCOUNTERED));
  EXPECT_EQ(CodeOf(cache->Child(L"..", Create::kNo)),
            static_cast<std::uint32_t>(ERROR_INVALID_NAME));
  EXPECT_EQ(CodeOf(cache->Child(L"a\\b", Create::kNo)),
            static_cast<std::uint32_t>(ERROR_INVALID_NAME));
}

}  // namespace
}  // namespace qi::native
