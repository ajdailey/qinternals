// PrivateFolder in an existing chosen folder that is not the user's, in a run as administrator:
// what it makes takes the entries of the folder it is made in.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/folders.h"
#include "qi/native/private_folder.h"
#include "qi/test_support/fake_run_user.h"
#include "qi/test_support/folder_dacl.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using test_support::AclEntry;
using test_support::EntriesOf;
using test_support::FakeRunUser;
using Create = PrivateFolder::Create;
using Ancestors = PrivateFolder::Ancestors;

constexpr std::array<std::byte, 4> kBytes{std::byte{'m'}, std::byte{'o'}, std::byte{'c'},
                                          std::byte{'k'}};
// What the tests' folder lets its children inherit for the user: read, add and delete, but neither
// full access nor a change of the security. A test without administrator rights needs that much.
constexpr const wchar_t* kUserInherits = L"0x1300af";

// Full access to `folder` alone for the user, and kUserInherits for what is made in it, beside
// `more`.
[[nodiscard]] bool Protect(const fs::path& folder, const std::wstring& more = {}) {
  const Result<std::wstring> user = CurrentUserSidText();
  return user && test_support::SetSecurity(
                     folder, std::format(L"D:P(A;;FA;;;{0})(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)"
                                         L"(A;OICI;{1};;;{0}){2}",
                                         *user, kUserInherits, more));
}

// Makes <name>\<key>\<file> in `cache` as a download does.
void Fill(const PrivateFolder& cache) {
  const Result<PrivateFile> file = cache.NewFile(L"new.partial");
  ASSERT_TRUE(file) << file.error().ToString();
  ASSERT_TRUE(file->Write(kBytes));
  const Result<PrivateFolder> name = cache.Child(L"mock.pdb", Create::kIfMissing);
  ASSERT_TRUE(name) << name.error().ToString();
  const Result<PrivateFolder> key = name->Child(L"ABC1", Create::kIfMissing);
  ASSERT_TRUE(key) << key.error().ToString();
  const Result<void> moved = file->MoveInto(*key, L"mock.pdb");
  ASSERT_TRUE(moved) << moved.error().ToString();
}

TEST(InheritedSecurityTest, WhatAnElevatedRunMakesInAFolderThatIsNotTheUsersInheritsEverything) {
  FakeRunUser user;
  for (const Result<bool>& elevated :
       {Result<bool>(true), Result<bool>(std::unexpected(Error::Win32(1, L"mock elevation")))}) {
    user.elevated = elevated;
    const test_support::ScopedTempDir dir;
    const fs::path root = dir.path() / L"Symbols";
    fs::create_directory(root);
    ASSERT_TRUE(Protect(root));
    const std::vector<AclEntry> before = EntriesOf(root);
    ASSERT_EQ(before.size(), 4U);
    const std::wstring user_name = before.front().trustee;
    for (const Create create : {Create::kIfMissing, Create::kNo}) {
      const Result<PrivateFolder> cache =
          PrivateFolder::Open(root.wstring(), create, Ancestors::kChecked, user);
      ASSERT_TRUE(cache) << cache.error().ToString();
      ASSERT_NO_FATAL_FAILURE(Fill(*cache));
      const Result<PrivateFile> there =
          cache->Child(L"mock.pdb", Create::kNo)
              .and_then([](const PrivateFolder& name) { return name.Child(L"ABC1", Create::kNo); })
              .and_then([](const PrivateFolder& key) { return key.ExistingFile(L"mock.pdb"); });
      EXPECT_TRUE(there) << there.error().ToString();
    }
    for (const fs::path& made : {root / L"mock.pdb", root / L"mock.pdb" / L"ABC1",
                                 root / L"mock.pdb" / L"ABC1" / L"mock.pdb"}) {
      const std::vector<AclEntry> entries = EntriesOf(made);
      EXPECT_EQ(entries.size(), 3U) << made;
      for (const AclEntry& entry : entries) {
        EXPECT_TRUE(entry.inherited()) << made;
        EXPECT_TRUE(entry.trustee != user_name || entry.rights == kUserInherits) << made;
      }
    }
    EXPECT_EQ(EntriesOf(root), before);
  }
}

TEST(InheritedSecurityTest, WhatIsMadeInTheUsersOwnFolderOrUnelevatedIsOwnerOnly) {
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
    const fs::path root = dir.path() / std::format(L"Symbols {}", ++number);
    fs::create_directory(root);
    const Result<PrivateFolder> cache =
        PrivateFolder::Open(root.wstring(), Create::kNo, Ancestors::kChecked, *user);
    ASSERT_TRUE(cache) << cache.error().ToString();
    ASSERT_NO_FATAL_FAILURE(Fill(*cache));
    EXPECT_EQ(HasOwnerOnlyAcl((root / L"mock.pdb").wstring()), Result<bool>(true));
    EXPECT_EQ(HasOwnerOnlyAcl((root / L"mock.pdb" / L"ABC1").wstring()), Result<bool>(true));
    const std::vector<AclEntry> file = EntriesOf(root / L"mock.pdb" / L"ABC1" / L"mock.pdb");
    ASSERT_EQ(file.size(), 1U);
    EXPECT_FALSE(file.front().inherited());
  }
  EXPECT_EQ(unelevated.asked, 0);
}

// The entries for children alone do not count against the folder itself, but would let the other
// account write in what is made.
TEST(InheritedSecurityTest, NothingIsMadeThatAnotherAccountCouldWrite) {
  FakeRunUser user;
  user.elevated = true;
  const test_support::ScopedTempDir dir;
  const fs::path root = dir.path() / L"Symbols";
  fs::create_directory(root);
  ASSERT_TRUE(Protect(root, L"(A;OICIIO;FA;;;WD)"));
  const Result<PrivateFolder> cache =
      PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kChecked, user);
  ASSERT_TRUE(cache) << cache.error().ToString();
  const Result<PrivateFile> file = cache->NewFile(L"new.partial");
  ASSERT_FALSE(file);
  EXPECT_EQ(file.error().code(), static_cast<std::uint32_t>(ERROR_ACCESS_DENIED));
  EXPECT_TRUE(file.error().operation().contains(L"S-1-1-0")) << file.error().ToString();
  const Result<PrivateFolder> name = cache->Child(L"mock.pdb", Create::kIfMissing);
  ASSERT_FALSE(name);
  EXPECT_EQ(name.error().code(), static_cast<std::uint32_t>(ERROR_ACCESS_DENIED));
  EXPECT_TRUE(fs::is_empty(root));
}

// CREATOR OWNER, as Program Files has it, stands for the owner of what is made.
TEST(InheritedSecurityTest, AnEntryForTheCreatorIsNoOtherAccount) {
  FakeRunUser user;
  user.elevated = true;
  const test_support::ScopedTempDir dir;
  const fs::path root = dir.path() / L"Symbols";
  fs::create_directory(root);
  ASSERT_TRUE(Protect(root, L"(A;OICIIO;FA;;;CO)"));
  const Result<PrivateFolder> cache =
      PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kChecked, user);
  ASSERT_TRUE(cache) << cache.error().ToString();
  ASSERT_NO_FATAL_FAILURE(Fill(*cache));
}

TEST(InheritedSecurityTest, AFolderThatIsThereKeepsItsAccessList) {
  FakeRunUser user;
  const test_support::ScopedTempDir dir;
  const fs::path root = dir.path() / L"Symbols";
  fs::create_directory(root);
  ASSERT_TRUE(Protect(root));
  {
    // An unelevated run made it: full access for the user.
    const Result<PrivateFolder> cache =
        PrivateFolder::Open(root.wstring(), Create::kNo, Ancestors::kChecked, user);
    ASSERT_TRUE(cache) << cache.error().ToString();
    ASSERT_TRUE(cache->Child(L"mock.pdb", Create::kIfMissing));
  }
  const std::vector<AclEntry> before = EntriesOf(root / L"mock.pdb");
  user.elevated = true;
  const Result<PrivateFolder> cache =
      PrivateFolder::Open(root.wstring(), Create::kNo, Ancestors::kChecked, user);
  ASSERT_TRUE(cache) << cache.error().ToString();
  ASSERT_NO_FATAL_FAILURE(Fill(*cache));
  EXPECT_EQ(EntriesOf(root / L"mock.pdb"), before);
  EXPECT_EQ(HasOwnerOnlyAcl((root / L"mock.pdb").wstring()), Result<bool>(true));
  // What is made in it takes its entries, as anything made there does.
  EXPECT_TRUE(std::ranges::all_of(EntriesOf(root / L"mock.pdb" / L"ABC1"), &AclEntry::inherited));
}

}  // namespace
}  // namespace qi::native
