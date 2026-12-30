// Admin lane: PrivateFolder in a folder made for Administrators and SYSTEM only, with the process's
// own elevation and ownership.

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/folders.h"
#include "qi/native/private_folder.h"
#include "qi/native/run_user.h"
#include "qi/test_support/folder_dacl.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using test_support::AclEntry;
using test_support::EntriesOf;
using Create = PrivateFolder::Create;
using Ancestors = PrivateFolder::Ancestors;

constexpr const wchar_t* kAdministrators = L"S-1-5-32-544";

// The process's user without a profile folder: the test's temporary folder is in the real one.
class UserWithoutProfile final : public RunUser {
 public:
  [[nodiscard]] Result<bool> Elevated() const override { return process_.Elevated(); }
  [[nodiscard]] Result<std::wstring> ProfileFolder() const override {
    return std::unexpected(Error::Win32(ERROR_FILE_NOT_FOUND, L"mock profile"));
  }
  [[nodiscard]] Result<bool> Owns(const HeldDirectory& folder) const override {
    return process_.Owns(folder);
  }

 private:
  ProcessRunUser process_;
};

// The second list has no entries for children: what is made gets full access for the same two
// accounts, not the process's default list.
TEST(InheritedSecurityAdminTest, TheUserGetsNoAccessInAnAdministratorsFolder) {
  for (const wchar_t* sddl :
       {L"O:BAD:P(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)", L"O:BAD:P(A;;FA;;;BA)(A;;FA;;;SY)"}) {
    const test_support::ScopedTempDir dir;
    const fs::path root = dir.path() / L"Symbols";
    fs::create_directory(root);
    ASSERT_TRUE(test_support::SetSecurity(root, sddl));
    const UserWithoutProfile user;
    for (int round = 0; round < 2; ++round) {
      const Result<PrivateFolder> cache =
          PrivateFolder::Open(root.wstring(), Create::kIfMissing, Ancestors::kChecked, user);
      ASSERT_TRUE(cache) << cache.error().ToString();
      const Result<PrivateFile> file = cache->NewFile(L"new.partial");
      ASSERT_TRUE(file) << file.error().ToString();
      const Result<PrivateFolder> key =
          cache->Child(L"mock.pdb", Create::kIfMissing).and_then([](const PrivateFolder& name) {
            return name.Child(L"ABC1", Create::kIfMissing);
          });
      ASSERT_TRUE(key) << key.error().ToString();
      const Result<void> moved = file->MoveInto(*key, L"mock.pdb");
      ASSERT_TRUE(moved) << moved.error().ToString();
    }
    for (const fs::path& made : {root / L"mock.pdb", root / L"mock.pdb" / L"ABC1",
                                 root / L"mock.pdb" / L"ABC1" / L"mock.pdb"}) {
      EXPECT_EQ(test_support::OwnerOf(made), kAdministrators) << made;
      const std::vector<AclEntry> entries = EntriesOf(made);
      EXPECT_EQ(entries.size(), 2U) << made;
      EXPECT_TRUE(std::ranges::all_of(entries, [](const AclEntry& entry) {
        return entry.trustee == L"BA" || entry.trustee == L"SY";
      })) << made;
    }
    const Result<PrivateFolder> again =
        PrivateFolder::Open(root.wstring(), Create::kNo, Ancestors::kChecked, user);
    ASSERT_TRUE(again) << again.error().ToString();
    EXPECT_TRUE(
        again->Child(L"mock.pdb", Create::kNo)
            .and_then([](const PrivateFolder& name) { return name.Child(L"ABC1", Create::kNo); })
            .and_then([](const PrivateFolder& key) { return key.ExistingFile(L"mock.pdb"); }));
  }
}

}  // namespace
}  // namespace qi::native
