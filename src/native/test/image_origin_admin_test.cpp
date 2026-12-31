// Admin lane: the folder of an image decides too, since a PDB beside it is read with it. Only an
// administrator can make files and folders the system's.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>
// sddl.h needs windows.h first.
#include <sddl.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <string>

#include "image_origin.h"
#include "known_folders.h"
#include "qi/common/expected.h"
#include "qi/native/devices.h"
#include "qi/native/processes.h"
#include "qi/native/symbol_helper.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;

// Administrators own it; they and SYSTEM may do everything, users read.
constexpr const wchar_t* kSystems = L"O:BAG:BAD:P(A;;FA;;;BA)(A;;FA;;;SY)(A;;0x1200A9;;;BU)";
// As kSystems, and users may add files.
constexpr const wchar_t* kUsersAdd =
    L"O:BAG:BAD:P(A;;FA;;;BA)(A;;FA;;;SY)(A;;0x1200A9;;;BU)(A;;0x2;;;BU)";

void Secure(const fs::path& path, const std::wstring& sddl) {
  wil::unique_hlocal_security_descriptor security;
  ASSERT_NE(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                 security.put(), nullptr),
            FALSE);
  const BOOL set = SetFileSecurityW(
      path.c_str(),
      OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
      security.get());
  const DWORD error = GetLastError();
  ASSERT_NE(set, FALSE) << error;
}

class ImageOriginAdminTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fs::create_directory(folder_);
    fs::copy_file(
        fs::path(WindowsDirectory().value_or(std::wstring())) / L"System32" / L"ntdll.dll", image_);
    Secure(image_, kSystems);
  }

  // The mock image where the folder above its own is the system's; it is closed again.
  [[nodiscard]] Result<std::optional<SystemFile>> Classify() const {
    return SymbolImage::Open(image_.wstring()).and_then([this](const SymbolImage& image) {
      return AsSystemFile(image.handle(), image.path(), Known(dir_.path()));
    });
  }

  // Whether the image is the system's when its folder has this security.
  [[nodiscard]] bool IsSystemsIn(const std::wstring& sddl) const {
    Secure(folder_, sddl);
    const auto system = Classify();
    EXPECT_TRUE(system) << (system ? std::wstring() : system.error().ToString());
    return system && system->has_value();
  }

  [[nodiscard]] const fs::path& folder() const { return folder_; }

 private:
  test_support::ScopedTempDir dir_;
  fs::path folder_ = dir_.path() / L"mock";
  fs::path image_ = folder_ / L"mock.dll";
};

// A PDB that a user put beside the image goes with it to the other helper.
TEST_F(ImageOriginAdminTest, AFolderWhereUsersCanPutAPdbIsNotTheSystems) {
  EXPECT_TRUE(IsSystemsIn(kSystems)) << "the control";
  EXPECT_FALSE(IsSystemsIn(kUsersAdd));
}

// The condition of an entry counts as true, so only the rights it gives matter.
TEST_F(ImageOriginAdminTest, AConditionalEntryCountsByItsRights) {
  const std::wstring systems = kSystems;
  EXPECT_TRUE(IsSystemsIn(systems + L"(XA;;0x1200A9;;;BU;(Member_of {SID(BU)}))"));
  EXPECT_FALSE(IsSystemsIn(systems + L"(XA;;0x2;;;BU;(Member_of {SID(BU)}))"));
}

// Not kOther: that would let any program choose the helper for the system's files.
TEST_F(ImageOriginAdminTest, AFolderSharedWithNobodyFailsTheImage) {
  Secure(folder(), kSystems);
  {
    const wil::unique_hfile alone = OpenAlone(folder());
    ASSERT_TRUE(alone);
    const auto refused = Classify();
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().code(), static_cast<std::uint32_t>(ERROR_SHARING_VIOLATION));
  }
  const auto after = Classify();
  ASSERT_TRUE(after) << after.error().ToString();
  EXPECT_TRUE(after->has_value());
}

// As a Store app's folder can be: the image keeps its names, from the other helper.
TEST_F(ImageOriginAdminTest, AFolderThisUserMayNotListIsNotTheSystems) {
  const auto restore = wil::scope_exit([this] { Secure(folder(), kSystems); });
  EXPECT_FALSE(IsSystemsIn(L"O:BAG:BAD:P(A;;0x1F01FE;;;BA)(A;;FA;;;SY)")) << "all but the listing";
}

// An owner can change the access list at any time.
TEST_F(ImageOriginAdminTest, AFolderOwnedByAUserIsNotTheSystems) {
  const auto user = ProcessHandle::Current().User();
  ASSERT_TRUE(user) << user.error().ToString();
  EXPECT_FALSE(IsSystemsIn(
      std::format(L"O:{}G:BAD:P(A;;FA;;;BA)(A;;FA;;;SY)(A;;0x1200A9;;;BU)", user->text)));
}

// No other folder takes the place of the checked one.
TEST_F(ImageOriginAdminTest, TheFolderIsHeld) {
  Secure(folder(), kSystems);
  const fs::path moved = folder().parent_path() / L"moved";
  {
    // An open image would hold its folder too; Classify has closed it.
    const auto system = Classify();
    ASSERT_TRUE(system) << system.error().ToString();
    ASSERT_TRUE(system->has_value());
    EXPECT_EQ(MoveFileExW(folder().c_str(), moved.c_str(), 0), FALSE);
  }
  EXPECT_NE(MoveFileExW(folder().c_str(), moved.c_str(), 0), FALSE) << GetLastError();
}

}  // namespace
}  // namespace qi::native
