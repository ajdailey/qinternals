// What limits a running symbol helper, read from the process that started it: its mitigation
// policies, job, token and inherited handles.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <array>
#include <cstddef>
#include <optional>

#include "helper_process.h"
#include "helper_start.h"
#include "low_token.h"
#include "qi/native/processes.h"
#include "qi/native/symbol_helper.h"
#include "qi/test_support/result_value.h"

namespace qi::native {
namespace {

using test_support::ValueOf;

constexpr DWORD kFirstFlag = 1;
constexpr DWORD kFirstTwoFlags = 3;

// The flags of one policy; every policy read here is one DWORD of them.
[[nodiscard]] std::optional<DWORD> PolicyOf(const HelperProcess& helper,
                                            PROCESS_MITIGATION_POLICY policy) {
  DWORD flags = 0;
  if (GetProcessMitigationPolicy(helper.process(), policy, &flags, sizeof(flags)) == FALSE) {
    ADD_FAILURE() << "policy " << policy << ": " << GetLastError();
    return std::nullopt;
  }
  return flags;
}

struct Policy {
  const char* name;
  PROCESS_MITIGATION_POLICY policy;
  DWORD flags;
};

TEST(SymbolHelperStartTest, EachMitigationPolicyIsOn) {
  const auto helper = HelperProcess::Start(RealHelper());
  ASSERT_TRUE(helper) << helper.error().ToString();
  constexpr std::array kPolicies{
      Policy{.name = "no image from a share or with a low label",
             .policy = ProcessImageLoadPolicy,
             .flags = kFirstTwoFlags},
      Policy{.name = "no extension point",
             .policy = ProcessExtensionPointDisablePolicy,
             .flags = kFirstFlag},
      Policy{.name = "strict handle checks",
             .policy = ProcessStrictHandleCheckPolicy,
             .flags = kFirstTwoFlags},
#ifndef __SANITIZE_ADDRESS__
      Policy{.name = "no dynamic code", .policy = ProcessDynamicCodePolicy, .flags = kFirstFlag},
      Policy{.name = "Microsoft's signature only",
             .policy = ProcessSignaturePolicy,
             .flags = kFirstFlag},
#endif
      Policy{
          .name = "no window calls", .policy = ProcessSystemCallDisablePolicy, .flags = kFirstFlag},
      Policy{.name = "no child process", .policy = ProcessChildProcessPolicy, .flags = kFirstFlag}};
  for (const Policy& policy : kPolicies) {
    EXPECT_EQ(PolicyOf(*helper, policy.policy).value_or(0) & policy.flags, policy.flags)
        << policy.name;
  }
}

TEST(SymbolHelperStartTest, WindowCallsAreAllowedWhenAskedFor) {
  HelperStart start = RealHelper();
  start.window_calls = WindowCalls::kAllowed;
  const auto helper = HelperProcess::Start(start);
  ASSERT_TRUE(helper) << helper.error().ToString();
  EXPECT_EQ(PolicyOf(*helper, ProcessSystemCallDisablePolicy).value_or(kFirstFlag) & kFirstFlag,
            0U);
}

TEST(SymbolHelperStartTest, ItsJobLimitsIt) {
  const auto helper = HelperProcess::Start(RealHelper());
  ASSERT_TRUE(helper) << helper.error().ToString();
  BOOL in_job = FALSE;
  ASSERT_NE(IsProcessInJob(helper->process(), helper->job(), &in_job), FALSE);
  EXPECT_NE(in_job, FALSE);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  ASSERT_NE(QueryInformationJobObject(helper->job(), JobObjectExtendedLimitInformation, &limits,
                                      sizeof(limits), nullptr),
            FALSE);
  EXPECT_EQ(limits.BasicLimitInformation.LimitFlags,
            DWORD{JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
                  JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION});
  EXPECT_EQ(limits.BasicLimitInformation.ActiveProcessLimit, 1U);
  EXPECT_EQ(limits.ProcessMemoryLimit, SymbolHelper::kMostMemory);
  JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
  ASSERT_NE(QueryInformationJobObject(helper->job(), JobObjectBasicUIRestrictions, &ui, sizeof(ui),
                                      nullptr),
            FALSE);
  const std::optional<bool> nested = ValueOf(ProcessHandle::Current().InJob());
  EXPECT_EQ(ui.UIRestrictionsClass, nested.value_or(true) ? 0U : DWORD{JOB_OBJECT_UILIMIT_ALL});
}

TEST(SymbolHelperStartTest, ItRunsWithTheLowToken) {
  const auto helper = HelperProcess::Start(RealHelper());
  ASSERT_TRUE(helper) << helper.error().ToString();
  wil::unique_handle token;
  ASSERT_NE(OpenProcessToken(helper->process(), TOKEN_QUERY, token.put()), FALSE);
  EXPECT_EQ(ValueOf(IntegrityOf(token.get())), DWORD{SECURITY_MANDATORY_LOW_RID});
  TOKEN_PRIVILEGES privileges{};
  DWORD size = 0;
  EXPECT_NE(
      GetTokenInformation(token.get(), TokenPrivileges, &privileges, sizeof(privileges), &size),
      FALSE)
      << "room for one privilege";
  EXPECT_LE(privileges.PrivilegeCount, 1U);
}

// An inherited handle has the same value in the child.
TEST(SymbolHelperStartTest, AnInheritableHandleOfTheProgramStaysOut) {
  SECURITY_ATTRIBUTES inheritable{
      .nLength = sizeof(inheritable), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE};
  const wil::unique_event_nothrow event(CreateEventW(&inheritable, TRUE, FALSE, nullptr));
  ASSERT_TRUE(event);
  const auto helper = HelperProcess::Start(RealHelper());
  ASSERT_TRUE(helper) << helper.error().ToString();
  wil::unique_handle there;
  if (DuplicateHandle(helper->process(), event.get(), GetCurrentProcess(), there.put(), 0, FALSE,
                      DUPLICATE_SAME_ACCESS) != FALSE) {
    static_cast<void>(SetEvent(there.get()));  // Fails for a handle of another kind.
  }
  EXPECT_EQ(WaitForSingleObject(event.get(), 0), DWORD{WAIT_TIMEOUT}) << "the helper has the event";
}

}  // namespace
}  // namespace qi::native
