// Admin lane: who may open the symbol helper of an elevated run, which holds images that only
// administrators may be able to read.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>
// These need windows.h first.
#include <aclapi.h>
#include <sddl.h>

#include <string>

#include "helper_process.h"
#include "helper_start.h"
#include "qi/native/elevation.h"
#include "qi/test_support/result_value.h"

namespace qi::native {
namespace {

[[nodiscard]] std::wstring AccessListOf(PSECURITY_DESCRIPTOR descriptor) {
  wil::unique_hlocal_string text;
  EXPECT_NE(ConvertSecurityDescriptorToStringSecurityDescriptorW(
                descriptor, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, text.put(), nullptr),
            FALSE);
  return text ? std::wstring(text.get()) : std::wstring();
}

TEST(SymbolHelperAdminTest, OnlySystemAndAdministratorsMayOpenTheHelper) {
  const auto elevation = test_support::ValueOf(QueryElevation());
  ASSERT_TRUE(elevation && elevation->elevated);
  const auto helper = HelperProcess::Start(RealHelper());
  ASSERT_TRUE(helper) << helper.error().ToString();
  wil::unique_hlocal_security_descriptor actual;
  ASSERT_EQ(GetSecurityInfo(helper->process(), SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                            nullptr, nullptr, nullptr, actual.put()),
            DWORD{ERROR_SUCCESS});
  // GENERIC_ALL as Windows maps it for a process. Both go through the same conversion, so the
  // rights are spelled alike.
  wil::unique_hlocal_security_descriptor expected;
  ASSERT_NE(
      ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;;0x1FFFFF;;;SY)(A;;0x1FFFFF;;;BA)", SDDL_REVISION_1, expected.put(), nullptr),
      FALSE);
  EXPECT_EQ(AccessListOf(actual.get()), AccessListOf(expected.get()));
}

}  // namespace
}  // namespace qi::native
