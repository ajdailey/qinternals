#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <optional>
#include <utility>

#include "qi/native/scoped_impersonation.h"
#include "qi/native/scoped_privilege.h"
#include "scoped_privilege_access.h"
#include "token_privileges.h"

namespace qi::native {
namespace {

using test_util::PrivilegeEnabled;
using test_util::ProcessToken;
using test_util::ThreadToken;

// SeIncreaseWorkingSetPrivilege: held and disabled in standard and elevated tokens alike.
constexpr const wchar_t* kWorkingSet = SE_INC_WORKING_SET_NAME;

TEST(ScopedPrivilegeTest, EnablesThenRestoresTheProcessToken) {
  const wil::unique_handle token = ProcessToken();
  ASSERT_TRUE(token);
  const std::optional<bool> before = PrivilegeEnabled(token.get(), kWorkingSet);
  ASSERT_TRUE(before.has_value()) << "the token does not hold SeIncreaseWorkingSetPrivilege";
  {
    const Result<ScopedPrivilege> privilege =
        ScopedPrivilege::Enable(Privilege::kIncreaseWorkingSet);
    ASSERT_TRUE(privilege.has_value()) << privilege.error().ToString();
    EXPECT_EQ(PrivilegeEnabled(token.get(), kWorkingSet), true);
  }
  EXPECT_EQ(PrivilegeEnabled(token.get(), kWorkingSet), before);
}

TEST(ScopedPrivilegeTest, MovedFromObjectRestoresNothing) {
  const wil::unique_handle token = ProcessToken();
  const std::optional<bool> before = PrivilegeEnabled(token.get(), kWorkingSet);
  Result<ScopedPrivilege> privilege = ScopedPrivilege::Enable(Privilege::kIncreaseWorkingSet);
  ASSERT_TRUE(privilege.has_value()) << privilege.error().ToString();
  {
    const ScopedPrivilege moved = *std::move(privilege);
    EXPECT_EQ(PrivilegeEnabled(token.get(), kWorkingSet), true);
  }
  EXPECT_EQ(PrivilegeEnabled(token.get(), kWorkingSet), before);
}

TEST(ScopedPrivilegeTest, MissingPrivilegeIsNotAllAssigned) {
  // SeTcbPrivilege: held by LocalSystem only, so standard and elevated tokens both lack it.
  const wil::unique_handle token = ProcessToken();
  if (PrivilegeEnabled(token.get(), SE_TCB_NAME).has_value()) {
    GTEST_SKIP() << "the token holds SeTcbPrivilege: the test runs as LocalSystem";
  }
  const Result<ScopedPrivilege> privilege = detail::PrivilegeAccess::EnableByName(SE_TCB_NAME);
  ASSERT_FALSE(privilege.has_value());
  EXPECT_EQ(privilege.error().code(), static_cast<std::uint32_t>(ERROR_NOT_ALL_ASSIGNED));
}

TEST(ScopedImpersonationTest, ThreadTokenExistsOnlyInsideTheScope) {
  ASSERT_FALSE(ThreadToken());
  {
    const Result<ScopedImpersonation> impersonation = ScopedImpersonation::Self();
    ASSERT_TRUE(impersonation.has_value()) << impersonation.error().ToString();
    EXPECT_TRUE(ThreadToken());
  }
  EXPECT_FALSE(ThreadToken());
}

TEST(ScopedImpersonationTest, PrivilegeInsideChangesTheThreadTokenOnly) {
  const wil::unique_handle process_token = ProcessToken();
  const std::optional<bool> process_before = PrivilegeEnabled(process_token.get(), kWorkingSet);
  const Result<ScopedImpersonation> impersonation = ScopedImpersonation::Self();
  ASSERT_TRUE(impersonation.has_value()) << impersonation.error().ToString();
  const wil::unique_handle thread_token = ThreadToken();
  ASSERT_TRUE(thread_token);
  {
    const Result<ScopedPrivilege> privilege =
        ScopedPrivilege::Enable(Privilege::kIncreaseWorkingSet);
    ASSERT_TRUE(privilege.has_value()) << privilege.error().ToString();
    EXPECT_EQ(PrivilegeEnabled(thread_token.get(), kWorkingSet), true);
    EXPECT_EQ(PrivilegeEnabled(process_token.get(), kWorkingSet), process_before);
  }
  EXPECT_EQ(PrivilegeEnabled(thread_token.get(), kWorkingSet), process_before);
}

}  // namespace
}  // namespace qi::native
